#include <mosaic/core/record.h>
#include <mosaic/log/checkpoint.h>
#include <mosaic/log/verify.h>

#include <limits>

namespace mosaic {

VerifyReport verify_store(const LogStore& store, const Verifier& verifier) {
    VerifyReport report;
    for (const auto& key : store.keys()) {
        ++report.logs;
        const auto head = store.head_seq(key);
        if (!head) {
            report.failure =
                VerifyFailure{.key = key, .seq = 0, .reason = "log is listed but has no head"};
            return report;
        }

        // A log retention has pruned starts after its checkpoint, and its first record links to
        // the hash the checkpoint names. The checkpoint is the writer's own signed statement, so
        // it is verified like a record: an unsigned or foreign one anchors nothing.
        Seq expected = first_held_seq(store, key);
        Hash previous{};
        if (expected != 0) {
            const auto checkpoint = stored_checkpoint(store, key);
            if (!checkpoint || !verify_checkpoint(*checkpoint, verifier)) {
                report.failure = VerifyFailure{
                    .key = key, .seq = expected, .reason = "checkpoint does not verify"};
                return report;
            }
            previous = checkpoint->hash;
        }
        if (expected > *head) {
            report.failure = VerifyFailure{
                .key = key, .seq = expected, .reason = "checkpoint is beyond the head"};
            return report;
        }
        const auto span = *head - expected;
        const auto count = span >= std::numeric_limits<std::size_t>::max()
                               ? std::numeric_limits<std::size_t>::max()
                               : static_cast<std::size_t>(span) + 1;
        for (const auto& record : store.read(key, expected, count)) {
            if (record.seq != expected) {
                report.failure =
                    VerifyFailure{.key = key,
                                  .seq = expected,
                                  .reason = "gap: expected sequence " + std::to_string(expected)};
                return report;
            }
            if (record.writer != key.writer || record.channel != key.channel) {
                report.failure = VerifyFailure{
                    .key = key, .seq = record.seq, .reason = "record belongs to another log"};
                return report;
            }

            const auto hash = record_hash_tagged(record);
            if (!hash) {
                report.failure = VerifyFailure{
                    .key = key, .seq = record.seq, .reason = "unknown hash algorithm"};
                return report;
            }
            if (!verifier.verify(record.writer, *hash, record.sig)) {
                report.failure = VerifyFailure{
                    .key = key, .seq = record.seq, .reason = "signature does not verify"};
                return report;
            }
            if (record.prev != previous) {
                report.failure = VerifyFailure{.key = key,
                                               .seq = record.seq,
                                               .reason = "link does not match the previous record"};
                return report;
            }

            previous = *hash;
            ++expected;
            ++report.records;
        }

        if (expected <= *head) {
            // read() stopped early: the tail is unreadable, which is a failure rather than a short
            // log.
            report.failure =
                VerifyFailure{.key = key,
                              .seq = expected,
                              .reason = "tail is unreadable; head claims " + std::to_string(*head)};
            return report;
        }
    }
    return report;
}

}  // namespace mosaic
