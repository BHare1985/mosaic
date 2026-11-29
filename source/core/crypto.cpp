#include <mosaic/core/crypto.h>

using std::make_pair;
using std::move;
using std::nullopt;
using std::optional;
using std::pair;
using std::size_t;
using std::uint32_t;
using std::uint64_t;
using std::uint8_t;

#ifdef MOSAIC_HAS_SODIUM
#include <sodium.h>

#endif

namespace mosaic {
namespace {
constexpr uint32_t kSha256K[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};

constexpr uint32_t rotr(uint32_t x, int n) {
    return (x >> n) | (x << (32 - n));
}
}  // namespace

Hash sha256(const uint8_t* data, size_t size) {
    uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                     0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};

    Bytes msg(data, data + size);
    msg.push_back(0x80);
    while (msg.size() % 64 != 56) {
        msg.push_back(0);
    }
    const uint64_t bits = static_cast<uint64_t>(size) * 8;
    for (int i = 7; i >= 0; --i) {
        msg.push_back(static_cast<uint8_t>(bits >> (8 * i)));
    }

    for (size_t chunk = 0; chunk < msg.size(); chunk += 64) {
        uint32_t w[64];
        for (int i = 0; i < 16; ++i) {
            const auto* p = &msg[chunk + (4 * static_cast<size_t>(i))];
            w[i] = (uint32_t{p[0]} << 24) | (uint32_t{p[1]} << 16) | (uint32_t{p[2]} << 8) | p[3];
        }
        for (int i = 16; i < 64; ++i) {
            const auto s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
            const auto s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        auto a = h[0];
        auto b = h[1];
        auto c = h[2];
        auto d = h[3];
        auto e = h[4];
        auto f = h[5];
        auto g = h[6];
        auto hh = h[7];
        for (int i = 0; i < 64; ++i) {
            const auto s1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
            const auto ch = (e & f) ^ (~e & g);
            const auto t1 = hh + s1 + ch + kSha256K[i] + w[i];
            const auto s0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
            const auto maj = (a & b) ^ (a & c) ^ (b & c);
            const auto t2 = s0 + maj;
            hh = g;
            g = f;
            f = e;
            e = d + t1;
            d = c;
            c = b;
            b = a;
            a = t1 + t2;
        }
        h[0] += a;
        h[1] += b;
        h[2] += c;
        h[3] += d;
        h[4] += e;
        h[5] += f;
        h[6] += g;
        h[7] += hh;
    }

    Hash out;
    for (size_t i = 0; i < 8; ++i) {
        for (size_t j = 0; j < 4; ++j) {
            out.bytes[(i * 4) + j] = static_cast<uint8_t>(h[i] >> (24 - 8 * j));
        }
    }
    return out;
}

Hash sha256(const Bytes& data) {
    return sha256(data.data(), data.size());
}

bool hash_algo_supported(HashAlgo algo) {
    // Whether BLAKE2b exists is a property of the build, not of the algorithm's name: one branch,
    // one answer.
#ifdef MOSAIC_HAS_SODIUM
    const bool have_blake2b = true;
#else
    const bool have_blake2b = false;
#endif
    switch (algo) {
        case HashAlgo::Sha256:
            return true;
        case HashAlgo::Blake2b:
            return have_blake2b;
    }
    return false;
}

optional<Hash> hash_with(HashAlgo algo, const Bytes& data) {
    switch (algo) {
        case HashAlgo::Sha256:
            return sha256(data);
        case HashAlgo::Blake2b:
#ifdef MOSAIC_HAS_SODIUM
            return Blake2bHasher{}.hash(data);
#else
            return nullopt;
#endif
    }
    return nullopt;
}

#ifdef MOSAIC_HAS_SODIUM

namespace {
/// libsodium must be initialised before any of its functions is used: it picks the fastest
/// implementations and seeds the random source. Idempotent and thread-safe on its side; the static
/// makes it once per process here. A failure leaves the primitives unusable, so every caller fails
/// closed on it.
bool sodium_ready() {
    static const bool ready = sodium_init() >= 0;
    return ready;
}
}  // namespace

// BLAKE2b with a 32-byte digest, so it fits the same Hash type as SHA-256. The algorithm is stamped
// into the record, so changing this default never invalidates an existing log.
Hash Blake2bHasher::hash(const Bytes& data) const {
    Hash out;
    if (!sodium_ready()) {
        return out;  // unreachable in practice; a zero digest matches nothing that was signed
    }
    crypto_generichash(out.bytes.data(), out.bytes.size(), data.data(), data.size(), nullptr, 0);
    return out;
}

Ed25519Signer::Ed25519Signer(Bytes public_key, Bytes secret_key)
    : public_key_(std::move(public_key)), secret_key_(std::move(secret_key)) {}

Bytes Ed25519Signer::sign(const Hash& record_hash) const {
    // A key of the wrong size would make libsodium read past the buffer. An empty signature is
    // what an unusable signer produces: it never verifies, so nothing is believed on its account.
    if (!sodium_ready() || secret_key_.size() != crypto_sign_SECRETKEYBYTES) {
        return {};
    }
    Bytes signature(crypto_sign_BYTES, 0);
    unsigned long long length = 0;
    crypto_sign_detached(signature.data(), &length, record_hash.bytes.data(),
                         record_hash.bytes.size(), secret_key_.data());
    signature.resize(static_cast<size_t>(length));
    return signature;
}

bool Ed25519Verifier::verify(const WriterId& writer, const Hash& record_hash,
                             const Bytes& signature) const {
    // The identity is text; anything that is not a hex key is simply not a key we can verify.
    const auto public_key = from_hex(writer);
    if (!public_key || public_key->size() != crypto_sign_PUBLICKEYBYTES) {
        return false;
    }
    if (signature.size() != crypto_sign_BYTES || !sodium_ready()) {
        return false;
    }
    return crypto_sign_verify_detached(signature.data(), record_hash.bytes.data(),
                                       record_hash.bytes.size(), public_key->data()) == 0;
}

optional<pair<Bytes, Bytes>> ed25519_generate() {
    if (!sodium_ready()) {
        return nullopt;  // no seeded random source: no key is better than a predictable one
    }
    Bytes public_key(crypto_sign_PUBLICKEYBYTES, 0);
    Bytes secret_key(crypto_sign_SECRETKEYBYTES, 0);
    if (crypto_sign_keypair(public_key.data(), secret_key.data()) != 0) {
        return nullopt;
    }
    return make_pair(std::move(public_key), std::move(secret_key));
}

#endif  // MOSAIC_HAS_SODIUM

}  // namespace mosaic
