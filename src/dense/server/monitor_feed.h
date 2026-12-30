#pragma once

// The in-memory feed behind the built-in monitor page's two data cards: the Recent requests
// table and the Model log. Ported from the ninfer-v100xN monitor with the request-log context
// slimmed to the fields the VoltaXceed dense server actually has at its request chokepoints:
// it is fed when a generation request completes, fails, or is rejected, so the table and the
// log never disagree with the [REQ] diagnostics.
//
// Every cell and every log line is rendered once, when the event arrives, from that event's own
// numbers. A figure the event cannot provide renders as an em dash -- the feed never estimates
// and never repeats a stale value into a new row.
//
// The header stays JSON-library free (cells are stored as rendered JSON text) so that headers
// including this one -- notably server/openai_server.h, which the host tests compile without
// the third_party include path -- never pull in nlohmann/json.

#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

namespace axd::server {

// The minimal per-request identity the feed needs: the server request number and the protocol
// the request arrived on ("openai" / "ollama" / "anthropic" / "?").
struct MonitorRequestContext {
    std::uint64_t id = 0;
    std::string protocol;
};

// The numbers one completed request carries. Every timing is in seconds; a figure the server
// cannot provide stays at its default and renders as an em dash.
struct MonitorRequestOutcome {
    std::string finish_reason = "done";
    long long prompt_tokens = 0;
    long long completion_tokens = 0;
    long long cache_hit_tokens = 0;
    bool has_ttft = false;
    double ttft_seconds = 0.0;
    double decode_seconds = 0.0;
    double prefill_seconds = 0.0;
    std::uint64_t drafted_tokens = 0;
    std::uint64_t accepted_tokens = 0;
};

class MonitorFeed {
public:
    // Bounds of the ring. The page asks for at most kRequestLimitCap table rows and
    // kLogLimitCap log lines; the ring holds the larger of the two so one bounded deque backs
    // both cards.
    static constexpr int kRequestLimitCap   = 200;
    static constexpr int kLogLimitCap       = 1000;
    static constexpr std::size_t kRingCap   = 1000;
    // How much of an existing JSONL file the startup seed reads: the newest tail, so seeding
    // stays cheap whatever the file has grown to.
    static constexpr std::uint64_t kSeedTailBytes = 2ull * 1024 * 1024;

    void record_done(const MonitorRequestContext& context, const MonitorRequestOutcome& outcome);
    void record_rejected(const MonitorRequestContext& context, const std::string& message);
    void record_error(const MonitorRequestContext& context, const std::string& message);

    // Reads the newest at most kSeedTailBytes of <path> and ingests the request_done,
    // request_error and request_rejected records it holds, oldest first. An empty path, a
    // missing file or an unreadable one seeds nothing and leaves the rings empty.
    void seed_from_jsonl_tail(const std::string& path);

    // GET /monitor/requests: {"columns": [...], "rows": [...], "kept": N, "totals": "..."},
    // rows newest first. `limit` is clamped to [1, kRequestLimitCap].
    std::string requests_json(int limit) const;
    // GET /monitor/log: {"lines": [{"seq": N, "text": "..."}], "source": "..."}, oldest first.
    // `limit` is clamped to [1, kLogLimitCap].
    std::string log_json(int limit) const;

private:
    struct DoneEvent {
        std::uint64_t timestamp_unix_ms   = 0;
        std::uint64_t id                 = 0;
        std::string protocol             = "?";
        std::string finish_reason        = "done";
        long long prompt_tokens          = 0;
        long long completion_tokens      = 0;
        long long cache_hit_tokens       = 0;
        long long computed_prefill_tokens = 0;
        bool has_ttft       = false;
        double ttft_seconds = 0.0;
        double decode_seconds   = 0.0;
        double prefill_seconds  = 0.0;
        std::uint64_t drafted_tokens  = 0;
        std::uint64_t accepted_tokens = 0;
    };

    struct Entry {
        std::uint64_t seq = 0;
        std::string cells_json;  // the rendered cell array, as JSON text
        std::string text;
    };

    void push_done(const DoneEvent& event);
    void push_error(std::uint64_t timestamp_unix_ms, std::uint64_t id,
                    const std::string& protocol, const std::string& message);
    void push_rejected(std::uint64_t timestamp_unix_ms, std::uint64_t id,
                       const std::string& protocol, const std::string& message);
    void append_locked(std::string cells_json, std::string text);

    mutable std::mutex mutex_;
    std::deque<Entry> entries_;
    std::uint64_t kept_ = 0;
    std::uint64_t seq_  = 0;
};

} // namespace axd::server
