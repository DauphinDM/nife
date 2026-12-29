#pragma once

#include "neatui.h"
#include "neat_doc.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <deque>
#include <string>
#include <string_view>
#include <vector>

namespace neatu {

inline void putLe16(std::uint8_t *p, std::uint16_t v) {
    p[0] = static_cast<std::uint8_t>(v & 0xFFu);
    p[1] = static_cast<std::uint8_t>((v >> 8) & 0xFFu);
}

inline void putLe32(std::uint8_t *p, std::uint32_t v) {
    p[0] = static_cast<std::uint8_t>(v & 0xFFu);
    p[1] = static_cast<std::uint8_t>((v >> 8) & 0xFFu);
    p[2] = static_cast<std::uint8_t>((v >> 16) & 0xFFu);
    p[3] = static_cast<std::uint8_t>((v >> 24) & 0xFFu);
}

inline void putLe64(std::uint8_t *p, std::uint64_t v) {
    putLe32(p, static_cast<std::uint32_t>(v & 0xFFFFFFFFu));
    putLe32(p + 4, static_cast<std::uint32_t>(v >> 32));
}

inline std::size_t utf8Prefix(std::string_view text, std::size_t maxBytes) {
    if (text.size() <= maxBytes) return text.size();
    std::size_t length = maxBytes;
    while (length > 0 && (static_cast<unsigned char>(text[length]) & 0xC0) == 0x80) --length;
    return length;
}

inline std::int32_t writeTextOut(std::string_view text, char *out, std::int32_t capacity) {
    if (!out || capacity < 0) return NEATUI_ERROR_INVALID_ARGUMENT;
    if (capacity == 0) return NEATUI_ERROR_BUFFER_TOO_SMALL;
    out[0] = 0;
    if (text.size() + 1 > static_cast<std::size_t>(capacity)) return NEATUI_ERROR_BUFFER_TOO_SMALL;
    if (!text.empty()) std::memcpy(out, text.data(), text.size());
    out[text.size()] = 0;
    return static_cast<std::int32_t>(text.size());
}

class EventQueue {
public:
    void push(std::uint16_t kind, std::string_view payload = {}, std::int32_t errorCode = 0) {
        if (events_.size() >= 64) {
            if (kind != NEATUI_EVENT_CLOSE_REQUESTED) return;
            events_.pop_front();
        }
        std::string frame(NEATUI_EVENT_HEADER_SIZE, '\0');
        if (kind == NEATUI_EVENT_LOAD_FAILED) {
            frame.resize(NEATUI_EVENT_HEADER_SIZE + sizeof(std::int32_t), '\0');
            std::memcpy(frame.data() + NEATUI_EVENT_HEADER_SIZE, &errorCode, sizeof(errorCode));
        }
        const std::size_t room = NEATUI_EVENT_MAX_SIZE - frame.size();
        const std::size_t take = std::min(room, payload.size());
        frame.append(payload.data(), take);
        const std::uint32_t total = static_cast<std::uint32_t>(frame.size());
        putLe32(reinterpret_cast<std::uint8_t *>(frame.data()), total);
        putLe16(reinterpret_cast<std::uint8_t *>(frame.data()) + 4, kind);
        putLe16(reinterpret_cast<std::uint8_t *>(frame.data()) + 6, 0);
        putLe64(reinterpret_cast<std::uint8_t *>(frame.data()) + 8, 0);
        events_.push_back(std::move(frame));
    }

    std::int32_t poll(void *out, std::int32_t capacity) {
        if (!out || capacity < static_cast<std::int32_t>(NEATUI_EVENT_HEADER_SIZE))
            return NEATUI_ERROR_INVALID_ARGUMENT;
        if (events_.empty()) return 0;
        const std::string &frame = events_.front();
        if (static_cast<std::size_t>(capacity) < frame.size()) return NEATUI_ERROR_BUFFER_TOO_SMALL;
        std::memcpy(out, frame.data(), frame.size());
        const std::int32_t written = static_cast<std::int32_t>(frame.size());
        events_.pop_front();
        return written;
    }

    bool empty() const { return events_.empty(); }

private:
    std::deque<std::string> events_;
};

class MessageQueue {
public:
    bool push(std::string message) {
        if (message.empty() || message.size() > NEATUI_MESSAGE_MAX_SIZE || message.find('\0') != std::string::npos)
            return false;
        if (messages_.size() >= 64 || bytes_ + message.size() > 2u * 1024u * 1024u) return false;
        bytes_ += message.size();
        messages_.push_back(std::move(message));
        return true;
    }

    std::int32_t poll(char *out, std::int32_t capacity) {
        if (!out || capacity <= 0) return NEATUI_ERROR_INVALID_ARGUMENT;
        if (messages_.empty()) return 0;
        const std::string &message = messages_.front();
        if (message.size() + 1 > static_cast<std::size_t>(capacity)) return NEATUI_ERROR_BUFFER_TOO_SMALL;
        std::memcpy(out, message.data(), message.size());
        out[message.size()] = 0;
        const std::int32_t written = static_cast<std::int32_t>(message.size());
        bytes_ -= message.size();
        messages_.pop_front();
        return written;
    }

    bool empty() const { return messages_.empty(); }

    void clear() {
        messages_.clear();
        bytes_ = 0;
    }

private:
    std::deque<std::string> messages_;
    std::size_t bytes_ = 0;
};

inline std::string eventMessage(const std::string &type, const std::string &id, const std::string &action,
                                const std::string &name, const std::string &value, bool boolValue = false,
                                bool isBool = false) {
    std::string out = "{\"neat\":\"event\",\"event\":\"" + jsonEscape(type) +
                      "\",\"id\":\"" + jsonEscape(id) + "\",\"action\":\"" + jsonEscape(action) +
                      "\",\"name\":\"" + jsonEscape(name) + "\",\"value\":";
    if (isBool) out += boolValue ? "true" : "false";
    else out += "\"" + jsonEscape(value) + "\"";
    out += "}";
    return out;
}

} // namespace neatu
