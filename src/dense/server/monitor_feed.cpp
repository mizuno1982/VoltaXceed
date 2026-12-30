#include "server/monitor_feed.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <sstream>
#include <vector>

namespace axd::server {
namespace {

using Json = nlohmann::json;

// The em dash every "this event cannot provide" cell renders as; the contract forbids
// estimates, so a missing figure stays visibly missing.
constexpr const char* kDash = "\xe2\x80\x94";

std::uint64_t now_unix_ms() {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch())
            .count());
}

// Server-local "HH:MM:SS" of an event's timestamp. A record without a timestamp renders the
// dash rather than an epoch date.
std::string time_cell(std::uint64_t timestamp_unix_ms) {
    if (timestamp_unix_ms == 0) { return kDash; }
    const std::time_t seconds = static_cast<std::time_t>(timestamp_unix_ms / 1000);
    std::tm broken{};
    if (localtime_r(&seconds, &broken) == nullptr) { return kDash; }
    char buffer[16];
    if (std::strftime(buffer, sizeof(buffer), "%H:%M:%S", &broken) == 0) { return kDash; }
    return buffer;
}

// en-US grouping without dragging in the C locale: 1234567 -> "1,234,567".
std::string fmt_n(long long value) {
    bool negative = value < 0;
    std::string digits = std::to_string(negative ? -value : value);
    for (std::size_t i = digits.size(); i > 3; i -= 3) { digits.insert(i - 3, 1, ','); }
    return negative ? "-" + digits : digits;
}

bool percent(long long numerator, long long denominator, long long& out) {
    if (denominator <= 0) { return false; }
    out = std::llround(100.0 * static_cast<double>(numerator) /
                       static_cast<double>(denominator));
    return true;
}

bool rate(double tokens, double seconds, double& out) {
    if (seconds <= 0.0) { return false; }
    out = tokens / seconds;
    return true;
}

std::string fmt_double(double value, int places) {
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%.*f", places, value);
    return buffer;
}

// The Status chip of a finished request. "ok" is the normal completion; the two capacity
// outcomes warn; a cancellation reads as muted. Anything else shows its raw token.
Json status_chip(const std::string& finish_reason) {
    if (finish_reason == "stop")           { return Json{{"t", "ok"},        {"c", "accent2"}}; }
    if (finish_reason == "stop_token")     { return Json{{"t", "ok"},        {"c", "accent2"}}; }
    if (finish_reason == "stop_string")    { return Json{{"t", "stop"},      {"c", "accent2"}}; }
    if (finish_reason == "length")         { return Json{{"t", "limit"},     {"c", "warn"} }; }
    if (finish_reason == "output_limit")   { return Json{{"t", "limit"},     {"c", "warn"} }; }
    if (finish_reason == "context_capacity") { return Json{{"t", "context"}, {"c", "warn"} }; }
    if (finish_reason == "cancelled")      { return Json{{"t", "cancelled"}, {"c", "muted"} }; }
    if (finish_reason == "none")           { return Json{{"t", "none"},      {"c", "muted"} }; }
    return Json{{"t", finish_reason}, {"c", "accent2"}};
}

Json column(const char* label, bool number = false, bool chip = false) {
    Json result{{"label", label}};
    if (number) { result["num"] = true; }
    if (chip)   { result["chip"] = true; }
    return result;
}

const Json& columns_json() {
    static const Json columns = Json::array({
        column("Time"),
        column("Req", true, false),
        column("Status", false, true),
        column("Prompt", true),
        column("Output", true),
        column("Cache", true),
        column("TTFT", true),
        column("Decode", true),
        column("Prefill", true),
        column("Draft/MTP accept", true),
    });
    return columns;
}

std::string message_or(const Json& record, const char* fallback) {
    if (!record.contains("error") || !record["error"].is_object()) {
        return fallback;
    }
    const std::string message = record["error"].value("message", std::string());
    return message.empty() ? fallback : message;
}

// Minimal JSON string escaping for the log feed (the header keeps nlohmann out, so the two
// JSON documents this file serves are assembled by hand around already-rendered pieces).
std::string json_escape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (const char c : s) {
        switch (c) {
        case '"':  out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n";  break;
        case '\r': out += "\\r";  break;
        case '\t': out += "\\t";  break;
        default:
            if (static_cast<unsigned char>(c) < 0x20) {
                char buf[8];
                std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned>(c));
                out += buf;
            } else {
                out += c;
            }
        }
    }
    return out;
}

} // namespace

void MonitorFeed::push_done(const DoneEvent& event) {
    const std::string when = time_cell(event.timestamp_unix_ms);
    long long cache_percent = 0;
    const bool has_cache_percent = percent(event.cache_hit_tokens, event.prompt_tokens,
                                           cache_percent);
    double decode_rate = 0.0;
    const bool has_decode_rate = rate(static_cast<double>(event.completion_tokens),
                                      event.decode_seconds, decode_rate);
    double prefill_rate = 0.0;
    const bool has_prefill_rate = rate(static_cast<double>(event.computed_prefill_tokens),
                                       event.prefill_seconds, prefill_rate);
    long long accept_percent = 0;
    const bool has_accept_percent =
        event.drafted_tokens > 0 &&
        percent(static_cast<long long>(event.accepted_tokens),
                static_cast<long long>(event.drafted_tokens), accept_percent);
    const std::string protocol = event.protocol.empty() ? "?" : event.protocol;

    Json cells = Json::array();
    cells.push_back(when);
    cells.push_back(event.id);
    cells.push_back(status_chip(event.finish_reason));
    cells.push_back(fmt_n(event.prompt_tokens));
    cells.push_back(fmt_n(event.completion_tokens));
    cells.push_back(has_cache_percent
                        ? fmt_n(event.cache_hit_tokens) + " (" +
                              std::to_string(cache_percent) + "%)"
                        : fmt_n(event.cache_hit_tokens));
    cells.push_back(event.has_ttft ? fmt_double(event.ttft_seconds, 2) + " s" : kDash);
    cells.push_back(has_decode_rate ? fmt_double(decode_rate, 1) : kDash);
    cells.push_back(has_prefill_rate ? fmt_double(prefill_rate, 0) : kDash);
    cells.push_back(has_accept_percent ? std::to_string(accept_percent) + "%" : kDash);

    std::string text = "req#" + std::to_string(event.id) + " done | " + protocol + " | " +
                       event.finish_reason + " | prompt " + fmt_n(event.prompt_tokens) +
                       " | output " + fmt_n(event.completion_tokens);
    if (has_cache_percent) {
        text += " | cache " + fmt_n(event.cache_hit_tokens) + " (" +
                std::to_string(cache_percent) + "%)";
    }
    if (event.has_ttft) {
        text += " | ttft " + fmt_double(event.ttft_seconds, 2) + " s";
    }
    if (has_decode_rate) {
        text += " | decode " + fmt_double(decode_rate, 1) + " tok/s";
    }
    if (has_prefill_rate) {
        text += " | prefill " + fmt_double(prefill_rate, 0) + " tok/s";
    }
    if (has_accept_percent) {
        text += " | mtp " + std::to_string(event.accepted_tokens) + "/" +
                std::to_string(event.drafted_tokens) + " (" +
                std::to_string(accept_percent) + "%)";
    }
    append_locked(cells.dump(), std::move(text));
    kept_ += 1;
}

void MonitorFeed::push_error(const std::uint64_t timestamp_unix_ms, const std::uint64_t id,
                             const std::string& protocol, const std::string& message) {
    Json cells = Json::array();
    cells.push_back(time_cell(timestamp_unix_ms));
    cells.push_back(id);
    cells.push_back(Json{{"t", "error"}, {"c", "err"}});
    for (int i = 0; i < 7; ++i) { cells.push_back(kDash); }
    append_locked(cells.dump(),
                  "[ERROR] req#" + std::to_string(id) + " failed | " +
                      (protocol.empty() ? "?" : protocol) + " | " + message);
    kept_ += 1;
}

void MonitorFeed::push_rejected(const std::uint64_t timestamp_unix_ms,
                                const std::uint64_t id, const std::string& protocol,
                                const std::string& message) {
    Json cells = Json::array();
    cells.push_back(time_cell(timestamp_unix_ms));
    cells.push_back(id);
    cells.push_back(Json{{"t", "rejected"}, {"c", "muted"}});
    for (int i = 0; i < 7; ++i) { cells.push_back(kDash); }
    append_locked(cells.dump(),
                  "[WARN] req#" + std::to_string(id) + " rejected | " +
                      (protocol.empty() ? "?" : protocol) + " | " + message);
    // A rejection never reached the model, so it does not count toward "kept".
}

void MonitorFeed::append_locked(std::string cells_json, std::string text) {
    seq_ += 1;
    entries_.push_back(Entry{seq_, std::move(cells_json), std::move(text)});
    if (entries_.size() > kRingCap) { entries_.pop_front(); }
}

void MonitorFeed::record_done(const MonitorRequestContext& context,
                              const MonitorRequestOutcome& outcome) {
    DoneEvent event;
    event.timestamp_unix_ms  = now_unix_ms();
    event.id                 = context.id;
    event.protocol           = context.protocol;
    event.finish_reason      = outcome.finish_reason.empty() ? "done" : outcome.finish_reason;
    event.prompt_tokens      = outcome.prompt_tokens;
    event.completion_tokens  = outcome.completion_tokens;
    event.cache_hit_tokens   = outcome.cache_hit_tokens;
    // What the engine actually computed this request, cache hits excluded.
    event.computed_prefill_tokens =
        std::max(0LL, static_cast<long long>(event.prompt_tokens) -
                          static_cast<long long>(event.cache_hit_tokens));
    event.has_ttft       = outcome.has_ttft;
    event.ttft_seconds   = outcome.ttft_seconds;
    event.decode_seconds = outcome.decode_seconds;
    event.prefill_seconds = outcome.prefill_seconds;
    event.drafted_tokens  = outcome.drafted_tokens;
    event.accepted_tokens = outcome.accepted_tokens;
    std::lock_guard lock(mutex_);
    push_done(event);
}

void MonitorFeed::record_error(const MonitorRequestContext& context,
                               const std::string& message) {
    std::lock_guard lock(mutex_);
    push_error(now_unix_ms(), context.id, context.protocol,
               message.empty() ? "error" : message);
}

void MonitorFeed::record_rejected(const MonitorRequestContext& context,
                                  const std::string& message) {
    std::lock_guard lock(mutex_);
    push_rejected(now_unix_ms(), context.id, context.protocol,
                  message.empty() ? "rejected" : message);
}

void MonitorFeed::seed_from_jsonl_tail(const std::string& path) {
    if (path.empty()) { return; }
    std::ifstream input(path, std::ios::binary);
    if (!input) { return; }
    input.seekg(0, std::ios::end);
    const std::streamoff size = input.tellg();
    if (size <= 0) { return; }
    const bool window_cut = size > static_cast<std::streamoff>(kSeedTailBytes);
    const std::streamoff start =
        window_cut ? size - static_cast<std::streamoff>(kSeedTailBytes) : 0;
    input.seekg(start);
    std::string content((std::istreambuf_iterator<char>(input)),
                        std::istreambuf_iterator<char>());
    bool first_line_torn = false;
    if (window_cut) {
        char boundary = 0;
        input.seekg(start - 1);
        input.get(boundary);
        first_line_torn = boundary != '\n';
    }

    struct SeededEvent {
        enum Kind { Done, Error, Rejected } kind = Done;
        DoneEvent event;
        std::string message;
    };
    std::vector<SeededEvent> seeded;
    std::istringstream lines(content);
    std::string line;
    while (std::getline(lines, line)) {
        if (first_line_torn) {
            first_line_torn = false;
            continue;
        }
        if (line.empty()) { continue; }
        const Json record = Json::parse(line, nullptr, false);
        if (record.is_discarded() || !record.is_object()) { continue; }
        const std::string event = record.value("event", std::string());
        if (event != "request_done" && event != "request_error" &&
            event != "request_rejected") {
            continue;
        }
        const Json request = record.contains("request") && record["request"].is_object()
                                 ? record["request"]
                                 : Json::object();
        const std::uint64_t id = request.value("request_id", std::uint64_t(0));
        std::string protocol = request.value("protocol", std::string());
        if (protocol.empty()) { protocol = "?"; }
        const std::uint64_t timestamp = record.value("timestamp_unix_ms", std::uint64_t(0));
        if (event == "request_done") {
            const Json result = record.contains("result") && record["result"].is_object()
                                    ? record["result"]
                                    : Json::object();
            const Json timings =
                record.contains("timings_seconds") && record["timings_seconds"].is_object()
                    ? record["timings_seconds"]
                    : Json::object();
            const Json speculative =
                record.contains("speculative") && record["speculative"].is_object()
                    ? record["speculative"]
                    : Json::object();
            DoneEvent done;
            done.timestamp_unix_ms = timestamp;
            done.id                = id;
            done.protocol          = protocol;
            std::string finish = result.value("finish_reason", std::string());
            done.finish_reason = finish.empty() ? "done" : finish;
            done.prompt_tokens     = result.value("prompt_tokens", 0LL);
            done.completion_tokens = result.value("completion_tokens", 0LL);
            done.cache_hit_tokens  = result.value("prefix_cache_hit_tokens", 0LL);
            if (result.contains("computed_prefill_tokens") &&
                result["computed_prefill_tokens"].is_number()) {
                done.computed_prefill_tokens =
                    result["computed_prefill_tokens"].get<long long>();
            } else {
                done.computed_prefill_tokens = done.prompt_tokens;
            }
            if (timings.contains("ttft") && timings["ttft"].is_number()) {
                done.has_ttft      = true;
                done.ttft_seconds  = timings["ttft"].get<double>();
            }
            if (timings.contains("decode") && timings["decode"].is_number()) {
                done.decode_seconds = timings["decode"].get<double>();
            }
            if (timings.contains("prefill") && timings["prefill"].is_number()) {
                done.prefill_seconds = timings["prefill"].get<double>();
            }
            if (speculative.contains("drafted_tokens") &&
                speculative["drafted_tokens"].is_number()) {
                done.drafted_tokens = speculative["drafted_tokens"].get<std::uint64_t>();
            }
            if (speculative.contains("accepted_tokens") &&
                speculative["accepted_tokens"].is_number()) {
                done.accepted_tokens = speculative["accepted_tokens"].get<std::uint64_t>();
            }
            seeded.push_back(SeededEvent{SeededEvent::Done, std::move(done), {}});
        } else if (event == "request_error") {
            DoneEvent error_event;
            error_event.timestamp_unix_ms = timestamp;
            error_event.id                = id;
            error_event.protocol          = protocol;
            seeded.push_back(SeededEvent{SeededEvent::Error, std::move(error_event),
                                         message_or(record, "error")});
        } else {
            std::string message;
            if (record.contains("reason") && record["reason"].is_string()) {
                message = record["reason"].get<std::string>();
            }
            if (message.empty()) { message = message_or(record, "rejected"); }
            DoneEvent rejected_event;
            rejected_event.timestamp_unix_ms = timestamp;
            rejected_event.id                = id;
            rejected_event.protocol          = protocol;
            seeded.push_back(SeededEvent{SeededEvent::Rejected, std::move(rejected_event),
                                         std::move(message)});
        }
    }

    std::lock_guard lock(mutex_);
    for (const SeededEvent& seeded_event : seeded) {
        switch (seeded_event.kind) {
        case SeededEvent::Done:
            push_done(seeded_event.event);
            break;
        case SeededEvent::Error:
            push_error(seeded_event.event.timestamp_unix_ms, seeded_event.event.id,
                       seeded_event.event.protocol, seeded_event.message);
            break;
        case SeededEvent::Rejected:
            push_rejected(seeded_event.event.timestamp_unix_ms, seeded_event.event.id,
                          seeded_event.event.protocol, seeded_event.message);
            break;
        }
    }
}

std::string MonitorFeed::requests_json(int limit) const {
    std::lock_guard lock(mutex_);
    const int wanted = limit < 1 ? 20 : std::min(limit, kRequestLimitCap);
    // Rows newest first; each row is the entry's pre-rendered cell array, so the document is
    // assembled by hand (the header keeps nlohmann out of this translation unit's interface).
    std::string rows;
    int emitted = 0;
    for (auto it = entries_.rbegin();
         it != entries_.rend() && emitted < wanted; ++it, ++emitted) {
        if (emitted > 0) rows += ',';
        rows += it->cells_json;
    }
    const std::string totals = "live \xc2\xb7 request log \xc2\xb7 showing " +
                               std::to_string(static_cast<std::size_t>(emitted)) + " of " +
                               fmt_n(static_cast<long long>(kept_));
    return "{\"columns\":" + columns_json().dump() +
           ",\"rows\":[" + rows + "],\"kept\":" + std::to_string(kept_) +
           ",\"totals\":\"" + json_escape(totals) + "\"}";
}

std::string MonitorFeed::log_json(int limit) const {
    std::lock_guard lock(mutex_);
    const int wanted = limit < 1 ? 200 : std::min(limit, kLogLimitCap);
    std::string lines;
    const std::size_t from = entries_.size() > static_cast<std::size_t>(wanted)
                                 ? entries_.size() - static_cast<std::size_t>(wanted)
                                 : 0;
    bool first = true;
    for (std::size_t i = from; i < entries_.size(); ++i) {
        if (!first) lines += ',';
        first = false;
        lines += "{\"seq\":" + std::to_string(entries_[i].seq) +
                 ",\"text\":\"" + json_escape(entries_[i].text) + "\"}";
    }
    return "{\"lines\":[" + lines + "],\"source\":\"live \xc2\xb7 voltaxceed request log\"}";
}

} // namespace axd::server
