// Edge cases found by the stability audit: each test pins one fix.
#include <mosaic/core/insecure_test_signer.h>
#include <mosaic/log/checkpoint.h>
#include <mosaic/log/log.h>
#include <mosaic/log/verify.h>
#include <mosaic/net/sim_network.h>
#include <mosaic/node/node.h>
#include <mosaic/proto/codec.h>
#include <mosaic/store/memory_log_store.h>

#include <doctest/doctest.h>
#include <limits>
#include <string>

using std::string;

using namespace mosaic;

namespace {
Bytes text(const string& s) {
    return Bytes(s.begin(), s.end());
}

Checkpoint checkpoint_at(const Record& record, const Signer& signer) {
    Checkpoint checkpoint;
    checkpoint.key = record.key();
    checkpoint.seq = record.seq;
    checkpoint.hash = *record_hash_tagged(record);
    checkpoint.hash_algo = record.hash_algo;
    return sign_checkpoint(std::move(checkpoint), signer);
}
}  // namespace

TEST_CASE("a pattern count the frame cannot hold is malformed, not an empty list") {
    // GetHeads: [len=5][id=8][count=5] - five patterns declared, none present.
    const Bytes frame{0, 0, 0, 5, 8, 0, 0, 0, 5};
    const auto decoded = decode_message(frame);
    CHECK_FALSE(decoded.ok());
    CHECK(decoded.status == DecodeStatus::Truncated);
}

TEST_CASE("age-only retention never drops the head") {
    SimNetwork net(1);
    SimTransport transport(net, "writer");
    MemoryLogStore store;
    Sha256Hasher hasher;
    InsecureTestSigner alice("alice");
    NodeConfig config;
    config.id = "writer";
    config.retention_max_age_ms = 10;  // everything is old; keep_min stays 0
    Node node(config, transport, store, hasher, alice);
    for (int i = 0; i < 3; ++i) {
        node.publish(alice, "audit.log", "t", text("r"), 1000);
    }
    const LogKey key{.writer = alice.id(), .channel = "audit.log"};

    const auto outcome = node.retain(alice, 100000);
    CHECK(outcome.dropped == 2);
    REQUIRE(store.head_seq(key));
    CHECK(*store.head_seq(key) == 2);

    // The writer carries on from its head rather than restarting at 0 (a self-fork).
    const auto next = node.publish(alice, "audit.log", "t", text("r"), 100001);
    REQUIRE(next);
    CHECK(next->seq == 3);

    // A second run starts from the first record still held and keeps the head again.
    const auto again = node.retain(alice, 200000);
    CHECK(again.dropped == 1);
    CHECK(*store.head_seq(key) == 3);
    CHECK(verify_store(store, alice).ok());
}

TEST_CASE("age retention stops at the first young record") {
    SimNetwork net(1);
    SimTransport transport(net, "writer");
    MemoryLogStore store;
    Sha256Hasher hasher;
    InsecureTestSigner alice("alice");
    NodeConfig config;
    config.id = "writer";
    config.retention_max_age_ms = 20000;
    Node node(config, transport, store, hasher, alice);
    node.publish(alice, "audit.log", "t", text("old"), 1000);
    node.publish(alice, "audit.log", "t", text("young"), 50000);
    node.publish(alice, "audit.log", "t", text("old-stamp"), 1000);
    CHECK(node.retain(alice, 60000).dropped == 1);
}

TEST_CASE("a pruned log still verifies from its checkpoint, and a forged one does not") {
    MemoryLogStore store;
    Sha256Hasher hasher;
    InsecureTestSigner alice("alice");
    LogWriter writer(store, hasher, alice, "events.a");
    Record second;
    for (int i = 0; i < 5; ++i) {
        const auto r = writer.append("t", text("x"), 1000);
        if (r.seq == 1) {
            second = r;
        }
    }
    REQUIRE(store.put_checkpoint(second.key(), encode_checkpoint(checkpoint_at(second, alice))));
    REQUIRE(store.truncate_before(second.key(), 2));
    CHECK(first_held_seq(store, second.key()) == 2);
    const auto report = verify_store(store, alice);
    CHECK(report.ok());
    CHECK(report.records == 3);

    InsecureTestSigner mallory("mallory");
    REQUIRE(store.put_checkpoint(second.key(), encode_checkpoint(checkpoint_at(second, mallory))));
    CHECK_FALSE(verify_store(store, alice).ok());
}

TEST_CASE("re-offering a record retention dropped is a duplicate, not a fork") {
    MemoryLogStore source;
    Sha256Hasher hasher;
    InsecureTestSigner alice("alice");
    LogWriter writer(source, hasher, alice, "events.a");
    std::vector<Record> records;
    for (int i = 0; i < 5; ++i) {
        records.push_back(writer.append("t", text("x"), 1000));
    }

    MemoryLogStore replica_store;
    ReplicaLog replica(replica_store, hasher, alice);
    for (const auto& r : records) {
        REQUIRE(replica.ingest(r) == IngestResult::Accepted);
    }
    const auto checkpoint = checkpoint_at(records[2], alice);
    replica.set_origin([&](const LogKey&, Seq seq) -> std::optional<Hash> {
        return seq == checkpoint.seq ? std::optional<Hash>(checkpoint.hash) : std::nullopt;
    });
    REQUIRE(replica_store.truncate_before(records[0].key(), 3));

    CHECK(replica.ingest(records[1]) == IngestResult::Duplicate);
    CHECK(replica.ingest(records[2]) == IngestResult::Duplicate);
    CHECK(replica.ingest_batch({records[1]})[0] == IngestResult::Duplicate);

    // A different record at the checkpointed sequence is still a fork.
    Record forged = records[2];
    forged.payload = text("other");
    forged.sig = alice.sign(*record_hash_tagged(forged));
    CHECK(replica.ingest(forged) == IngestResult::Fork);
}

TEST_CASE("a head of UINT64_MAX still asks for records") {
    SimNetwork net(1);
    SimTransport transport(net, "f");
    SimTransport evil(net, "evil");
    MemoryLogStore store;
    Sha256Hasher hasher;
    InsecureTestSigner alice("alice");
    NodeConfig config;
    config.id = "f";
    Node node(config, transport, store, hasher, alice);
    REQUIRE(node.follow("events.>"));
    evil.send("f", HeadMsg{.key = {.writer = alice.id(), .channel = "events.a"},
                           .seq = std::numeric_limits<Seq>::max(),
                           .hash = Hash{}});
    net.advance(10000);
    node.pump(10000);
    CHECK(node.counters().fetches_sent == 1);
    CHECK(node.counters().credit_drops == 0);
}

TEST_CASE("an acknowledgement beyond the head releases nothing that does not exist") {
    SimNetwork net(1);
    SimTransport transport(net, "writer");
    SimTransport r1(net, "r1");
    MemoryLogStore store;
    Sha256Hasher hasher;
    InsecureTestSigner alice("alice");
    NodeConfig config;
    config.id = "writer";
    config.min_replicas = 1;
    Node node(config, transport, store, hasher, alice);
    for (int i = 0; i < 3; ++i) {
        node.publish(alice, "audit.log", "t", text("r"), 1000);
    }
    r1.send("writer", AckMsg{.key = {.writer = alice.id(), .channel = "audit.log"}, .seq = 100});
    net.advance(10000);
    node.pump(10000);
    for (int i = 0; i < 3; ++i) {
        node.publish(alice, "audit.log", "t", text("r"), 10001);
    }
    CHECK(node.retained_records() == 3);  // seq 3..5 are not yet held by any replica
    CHECK(node.counters().retention_shortfall == 0);
}

TEST_CASE("following a pattern twice is one subscription") {
    SimNetwork net(1);
    SimTransport transport(net, "f");
    MemoryLogStore store;
    Sha256Hasher hasher;
    InsecureTestSigner alice("alice");
    NodeConfig config;
    config.id = "f";
    Node node(config, transport, store, hasher, alice);
    CHECK(node.follow("events.>"));
    CHECK(node.follow("events.>"));
    CHECK(node.following().size() == 1);
    CHECK(node.unfollow("events.>"));
    CHECK(node.following().empty());
}

#ifdef MOSAIC_HAS_SODIUM
TEST_CASE("a signer with a short secret key signs nothing instead of reading past it") {
    const auto keypair = ed25519_generate();
    REQUIRE(keypair);
    Ed25519Signer signer(keypair->first, Bytes(10, 1));
    CHECK(signer.sign(Hash{}).empty());
}

TEST_CASE("a writer resumed under a new hash algorithm links to what the head really hashed to") {
    MemoryLogStore store;
    InsecureTestSigner alice("alice");
    Sha256Hasher sha;
    Blake2bHasher blake;
    const auto first = LogWriter(store, sha, alice, "events.a").append("t", text("a"), 1);
    const auto second = LogWriter(store, blake, alice, "events.a").append("t", text("b"), 2);
    CHECK(second.prev == *record_hash_tagged(first));

    MemoryLogStore replica_store;
    ReplicaLog replica(replica_store, blake, alice);
    CHECK(replica.ingest(first) == IngestResult::Accepted);
    CHECK(replica.ingest(second) == IngestResult::Accepted);
    CHECK(verify_store(store, alice).ok());
}
#endif
