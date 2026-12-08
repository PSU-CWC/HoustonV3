#pragma once

#include "asio.hpp"
#include <atomic>
#include <deque>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#if defined(__APPLE__)
#include <sys/ioctl.h>
#include <IOKit/serial/ioss.h>
#endif

#include "../Dispatcher.h"
#include "DataProducer.h"

/*
 * Reads the serial port on a background thread, splits the stream into COBS frames
 * at each 0x00 and hands every frame straight to the Dispatcher on that thread.
 * Decoding and CSV logging therefore keep up with the device even when the UI is
 * slow, minimised or busy (the old version only drained the port once per frame and
 * dropped packets once 1024 were waiting).
 */
class SerialProducer : public DataProducer {

public:
    explicit SerialProducer(Dispatcher *dispatcher)
            : DataProducer("SerialProducer"), dispatcher_(dispatcher), io_context_(),
              work_guard_(asio::make_work_guard(io_context_)), serial_(io_context_) {
        accumulator_.reserve(kMaxFrame);
    }

    void setPort(const std::string &port_name) {
        portName_ = port_name;
    }

    void setBaudRate(unsigned int baud) {
        baud_ = baud;
    }

    void init() override {
    }

    bool start() override {
        if (portName_.empty()) {
            setError("Port name is not set.");
            return false;
        }
        std::error_code ec;
        serial_.open(portName_, ec);
        if (ec) {
            setError("Failed to open " + portName_ + ": " + ec.message());
            return false;
        }

        // Use the error_code overloads: the throwing ones crashed the app when a
        // USB adapter rejected an option.
        using namespace asio;
        serial_.set_option(serial_port_base::character_size(8), ec);
        if (!ec) serial_.set_option(serial_port_base::stop_bits(serial_port_base::stop_bits::one), ec);
        if (!ec) serial_.set_option(serial_port_base::parity(serial_port_base::parity::none), ec);
        if (!ec) serial_.set_option(serial_port_base::flow_control(serial_port_base::flow_control::none), ec);
        if (ec) {
            setError("Failed to configure " + portName_ + ": " + ec.message());
            serial_.close(ec);
            return false;
        }
        if (!applyBaudRate()) {
            serial_.close(ec);
            return false;
        }

        status = true;
        start_read();
        background_thread_ = std::thread([this]() {
            io_context_.run();
        });
        return true;
    }

    void stop() override {
        status = false;
        io_context_.stop();
        if (background_thread_.joinable()) {
            background_thread_.join();
        }
        std::error_code ec;
        serial_.close(ec);
    }

    ~SerialProducer() override {
        stop();
    }

    void produce(Dispatcher * /*dispatcher*/) override {
        // Frames are dispatched on the serial thread as they arrive; nothing to do here.
    }

    void send_data(Dispatcher *dispatcher) override {
        if (!status) {
            dispatcher->clearTxData();
            return;
        }
        for (auto &data: dispatcher->takeTxData()) {
            asio::post(io_context_, [this, data = std::move(data)]() mutable {
                bool write_in_progress = !tx_queue_.empty();
                tx_queue_.push_back(std::move(data));
                if (!write_in_progress) {
                    start_write();
                }
            });
        }
    }

    std::string lastError() override {
        std::lock_guard<std::mutex> lock(error_mutex_);
        return lastError_;
    }

private:
    static constexpr size_t kMaxFrame = 16384;

    Dispatcher *dispatcher_;
    asio::io_context io_context_;
    asio::executor_work_guard<asio::io_context::executor_type> work_guard_;
    asio::serial_port serial_;
    std::thread background_thread_;
    std::string portName_;
    unsigned int baud_ = 115200;

    std::deque<std::vector<uint8_t>> tx_queue_;   // only touched on the io thread
    uint8_t raw_rx_buffer_[4096];
    std::vector<uint8_t> accumulator_;           // only touched on the io thread

    std::mutex error_mutex_;
    std::string lastError_;

    void setError(const std::string &msg) {
        std::cerr << "SerialProducer: " << msg << std::endl;
        std::lock_guard<std::mutex> lock(error_mutex_);
        lastError_ = msg;
    }

    bool applyBaudRate() {
        std::error_code ec;
        serial_.set_option(asio::serial_port_base::baud_rate(baud_), ec);
#if defined(__APPLE__)
        // macOS termios has no B460800/B921600..., so asio rejects those rates.
        // IOSSIOSPEED sets any rate the driver supports. It must come after all
        // other termios changes or they would reset the speed.
        if (ec) {
            speed_t speed = baud_;
            if (ioctl(serial_.native_handle(), IOSSIOSPEED, &speed) == -1) {
                setError("Baud rate " + std::to_string(baud_) + " is not supported by " + portName_);
                return false;
            }
            ec.clear();
        }
#endif
        if (ec) {
            setError("Baud rate " + std::to_string(baud_) + " rejected: " + ec.message());
            return false;
        }
        return true;
    }

    void start_read() {
        serial_.async_read_some(asio::buffer(raw_rx_buffer_, sizeof(raw_rx_buffer_)),
            [this](const std::error_code &ec, std::size_t bytes_transferred) {
                if (ec) {
                    if (ec != asio::error::operation_aborted) {
                        // Device unplugged or reset: tell the UI instead of silently going quiet.
                        setError("Read error: " + ec.message());
                        status = false;
                    }
                    return;
                }
                dispatcher_->stats.bytesRx += bytes_transferred;
                for (size_t i = 0; i < bytes_transferred; ++i) {
                    uint8_t byte = raw_rx_buffer_[i];
                    accumulator_.push_back(byte);
                    if (byte == 0x00) {
                        if (accumulator_.size() > 1) {  // a lone 0x00 is a frame delimiter
                            dispatcher_->dispatchData(std::move(accumulator_));
                            accumulator_ = std::vector<uint8_t>();
                            accumulator_.reserve(512);
                        } else {
                            accumulator_.clear();
                        }
                    } else if (accumulator_.size() >= kMaxFrame) {
                        // no delimiter for too long: garbage, start over
                        dispatcher_->stats.oversizeFrames++;
                        accumulator_.clear();
                    }
                }
                start_read();
            });
    }

    void start_write() {
        asio::async_write(serial_, asio::buffer(tx_queue_.front()),
            [this](const std::error_code &ec, std::size_t bytes) {
                if (ec) {
                    // Drop what is queued; leaving the failed packet at the front
                    // would block every later write forever.
                    tx_queue_.clear();
                    if (ec != asio::error::operation_aborted) {
                        setError("Write error: " + ec.message());
                    }
                    return;
                }
                dispatcher_->stats.bytesTx += bytes;
                tx_queue_.pop_front();
                if (!tx_queue_.empty()) {
                    start_write();
                }
            });
    }
};
