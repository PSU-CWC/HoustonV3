#pragma once

#include <deque>
#include <mutex>
#include <optional>
#include <atomic>
#include "DataConsumer.h"

// Decodes packets on the serial thread and queues the results for the UI thread.
template<typename T>
class TypedConsumer : public DataConsumer {
protected:
    std::deque<T> queue;
    std::mutex mutex;
    size_t capacity;
    std::atomic<uint64_t> dropped{0};

    virtual T decode(std::vector<uint8_t> &data) = 0;

public:
    explicit TypedConsumer(size_t capacity = 2000) : capacity(capacity) {}

    void consume(std::vector<uint8_t> data) override {
        T decodedVal = decode(data);
        std::lock_guard<std::mutex> lock(mutex);
        if (queue.size() >= capacity) {
            // The UI is not keeping up: drop the oldest instead of growing forever.
            queue.pop_front();
            dropped++;
        }
        queue.push_back(std::move(decodedVal));
    }

    std::optional<T> pop() {
        std::lock_guard<std::mutex> lock(mutex);
        if (queue.empty()) {
            return std::nullopt;
        }
        T val = std::move(queue.front());
        queue.pop_front();
        return val;
    }

    bool isEmpty() {
        std::lock_guard<std::mutex> lock(mutex);
        return queue.empty();
    }

    // True when the queue is more than half full, i.e. the UI is falling behind.
    bool isFillingUpTooFast() {
        std::lock_guard<std::mutex> lock(mutex);
        return queue.size() > capacity / 2;
    }

    uint64_t droppedCount() const { return dropped.load(); }
};
