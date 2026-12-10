#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <optional>
#include <sodium.h>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace
{

using Bytes          = std::vector<unsigned char>;
using PublicKey      = std::array<unsigned char, crypto_sign_ed25519_PUBLICKEYBYTES>;
using SecretKey      = std::array<unsigned char, crypto_sign_ed25519_SECRETKEYBYTES>;
using SignatureBytes = std::array<unsigned char, crypto_sign_ed25519_BYTES>;
using Digest         = std::array<unsigned char, crypto_hash_sha256_BYTES>;

struct KeyPair
{
    KeyPair()                          = default;
    KeyPair(const KeyPair&)            = delete;
    KeyPair& operator=(const KeyPair&) = delete;

    ~KeyPair()
    {
        sodium_memzero(secretKey_.data(), secretKey_.size());
    }

    PublicKey publicKey_{};
    SecretKey secretKey_{};
};

struct Payload
{
    std::string_view path_;
    std::string_view contents_;
};

struct BundleView
{
    std::string_view canonicalManifest_;
    std::string_view rawManifest_;
    // 已解析的测试夹具字段；生产实现必须由严格 JSON 解析器提供。
    // Parsed fixture fields; production code must obtain them from a strict JSON parser.
    std::string_view         pluginId_;
    std::string_view         manifestKeyId_;
    std::span<const Payload> payload_;
};

constexpr int              kSignatureVersion   = 1;
constexpr std::string_view kSignatureAlgorithm = "Ed25519";
constexpr std::string_view kHashAlgorithm      = "SHA-256";

// 已解码的签名记录，不是 signature.json 解析器。
// Decoded signature record, not a signature.json parser.
struct DetachedSignature
{
    std::string      keyId_;
    PublicKey        publicKey_{};
    std::string      publicKeyFingerprint_;
    SignatureBytes   bytes_{};
    int              version_   = kSignatureVersion;
    std::string_view algorithm_ = kSignatureAlgorithm;
    std::string_view hash_      = kHashAlgorithm;
};

// 由宿主提供的插件公钥绑定，不读取包内关于自身身份的声明。
// Host-owned plugin key binding, not an assertion made by the package.
struct PublisherBinding
{
    std::string_view pluginId_;
    PublicKey        publicKey_;
    bool             official_ = false;
};

enum class TrustState : std::uint8_t
{
    Rejected,
    Trusted,
    UntrustedSigner,
};

void append_length(Bytes& message, std::uint64_t length)
{
    constexpr int kBitsPerByte = 8;
    constexpr int kFirstShift  = (sizeof(length) - 1) * kBitsPerByte;
    for (int shift = kFirstShift; shift >= 0; shift -= kBitsPerByte)
    {
        message.push_back(static_cast<unsigned char>(length >> shift));
    }
}

void append_field(Bytes& message, std::string_view field)
{
    append_length(message, field.size());
    message.insert(message.end(), field.begin(), field.end());
}

bool append_hash(Bytes& message, std::string_view input)
{
    Digest digest{};
    if (crypto_hash_sha256(digest.data(), reinterpret_cast<const unsigned char*>(input.data()), input.size()) != 0)
    {
        return false;
    }
    message.insert(message.end(), digest.begin(), digest.end());
    return true;
}

std::optional<Bytes> signature_message(BundleView bundle)
{
    std::vector<Payload> sorted(bundle.payload_.begin(), bundle.payload_.end());
    std::ranges::sort(sorted, {}, &Payload::path_);
    if (std::ranges::adjacent_find(sorted, {}, &Payload::path_) != sorted.end())
    {
        return std::nullopt;
    }

    // 使用独立域标识和长度前缀，区分签名消息及各字段边界。
    // Use a distinct domain and length prefixes to separate the signature message and fields.
    Bytes message;
    append_field(message, "ToneFerry/plugin-signature-spike/test-only");
    append_field(message, bundle.canonicalManifest_);
    if (!append_hash(message, bundle.rawManifest_))
    {
        return std::nullopt;
    }
    append_length(message, sorted.size());
    for (const auto& [path, contents] : sorted)
    {
        if (path.empty() || path == "manifest.json" || path == "signature.json")
        {
            return std::nullopt;
        }
        append_field(message, path);
        if (!append_hash(message, contents))
        {
            return std::nullopt;
        }
    }
    return message;
}

std::string fingerprint(const PublicKey& publicKey)
{
    Digest digest{};
    crypto_hash_sha256(digest.data(), publicKey.data(), publicKey.size());

    constexpr char kHex[] = "0123456789abcdef";
    std::string    result = "sha256:";
    result.reserve(7 + digest.size() * 2);
    for (const auto byte : digest)
    {
        result.push_back(kHex[byte >> 4]);
        result.push_back(kHex[byte & 0x0F]);
    }
    return result;
}

std::optional<DetachedSignature> sign(BundleView bundle, const KeyPair& key)
{
    const auto message = signature_message(bundle);
    if (!message)
    {
        return std::nullopt;
    }

    DetachedSignature record{
        .keyId_                = std::string{bundle.manifestKeyId_},
        .publicKey_            = key.publicKey_,
        .publicKeyFingerprint_ = fingerprint(key.publicKey_),
        .bytes_                = {},
    };
    unsigned long long signatureSize = 0;
    if (crypto_sign_ed25519_detached(record.bytes_.data(), &signatureSize, message->data(), message->size(),
                                     key.secretKey_.data()) != 0 ||
        signatureSize != record.bytes_.size())
    {
        return std::nullopt;
    }
    return record;
}

TrustState verify(BundleView bundle, const DetachedSignature* signature, std::span<const PublicKey> trustStore,
                  std::span<const PublisherBinding> bindings = {})
{
    if (signature == nullptr || bundle.pluginId_.empty())
    {
        return TrustState::Rejected;
    }
    const auto& record = *signature;
    if (record.version_ != kSignatureVersion || record.algorithm_ != kSignatureAlgorithm ||
        record.hash_ != kHashAlgorithm || record.keyId_.empty() || record.keyId_ != bundle.manifestKeyId_ ||
        fingerprint(record.publicKey_) != record.publicKeyFingerprint_)
    {
        return TrustState::Rejected;
    }

    // 包内公钥可用于验签，但不能凭自报 keyId 或指纹建立发布者信任。
    // A bundled public key can verify the signature but cannot establish publisher trust.
    const auto message = signature_message(bundle);
    if (!message || crypto_sign_ed25519_verify_detached(record.bytes_.data(), message->data(), message->size(),
                                                        record.publicKey_.data()) != 0)
    {
        return TrustState::Rejected;
    }

    const bool trusted = std::ranges::contains(trustStore, record.publicKey_);
    // 通用发布者信任不授权接管已有插件；官方保留 ID 即使未安装也受保护。
    // Publisher trust does not authorize replacing an installed ID; official IDs are protected before install.
    for (const auto& binding : bindings)
    {
        if (binding.pluginId_ == bundle.pluginId_ &&
            (binding.publicKey_ != record.publicKey_ || (binding.official_ && !trusted)))
        {
            return TrustState::Rejected;
        }
    }
    return trusted ? TrustState::Trusted : TrustState::UntrustedSigner;
}

void expect(bool condition, const char* scenario, bool& passed)
{
    if (!condition)
    {
        std::cerr << "Unexpected verification result: " << scenario << '\n';
        passed = false;
    }
}

}  // namespace

int main()
{
    if (sodium_init() < 0)
    {
        std::cerr << "Cannot initialize libsodium\n";
        return EXIT_FAILURE;
    }

    KeyPair signer;
    KeyPair unrelated;
    if (crypto_sign_ed25519_keypair(signer.publicKey_.data(), signer.secretKey_.data()) != 0 ||
        crypto_sign_ed25519_keypair(unrelated.publicKey_.data(), unrelated.secretKey_.data()) != 0)
    {
        std::cerr << "Cannot generate ephemeral test key pairs\n";
        return EXIT_FAILURE;
    }

    constexpr std::string_view kEyId        = "toneferry.spike.test-only";
    constexpr std::string_view kRawManifest = R"({
  "manifestVersion": 1,
  "id": "org.toneferry.spike.local-file",
  "version": "0.0.0",
  "entry": "index.js",
  "permissions": {"localMedia": true},
  "signer": {"keyId": "toneferry.spike.test-only"}
})";
    constexpr std::string_view kCanonicalManifest =
        R"({"entry":"index.js","id":"org.toneferry.spike.local-file","manifestVersion":1,)"
        R"("permissions":{"localMedia":true},"signer":{"keyId":"toneferry.spike.test-only"},"version":"0.0.0"})";
    const std::array payload{
        Payload{"resources/info.txt", "Synthetic local-file Provider fixture\n"                 },
        Payload{"index.js",           "export default { async importLocal() { return []; } };\n"},
    };
    const BundleView bundle{kCanonicalManifest, kRawManifest, "org.toneferry.spike.local-file", kEyId, payload};
    const std::array<PublicKey, 1> trustedKeys{signer.publicKey_};
    const auto                     signature                 = sign(bundle, signer);
    const auto                     signatureWithDifferentKey = sign(bundle, unrelated);
    if (!signature || !signatureWithDifferentKey)
    {
        std::cerr << "Signing the fixtures failed\n";
        return EXIT_FAILURE;
    }

    bool       passed        = true;
    const auto verifyFixture = [&](BundleView candidate) { return verify(candidate, &*signature, trustedKeys); };
    const auto rejectPayload = [&](std::span<const Payload> payloadEntries, const char* scenario) {
        auto candidate     = bundle;
        candidate.payload_ = payloadEntries;
        expect(verifyFixture(candidate) == TrustState::Rejected, scenario, passed);
    };
    expect(verifyFixture(bundle) == TrustState::Trusted, "valid trusted signer", passed);
    expect(verify(bundle, &*signature, {}) == TrustState::UntrustedSigner, "valid unknown signer", passed);
    expect(verify(bundle, &*signatureWithDifferentKey, trustedKeys) == TrustState::UntrustedSigner,
           "valid unknown key reusing the trusted key ID", passed);
    expect(verify(bundle, nullptr, trustedKeys) == TrustState::Rejected, "missing signature record", passed);

    constexpr std::string_view kNextManifest =
        R"({"entry":"index.js","id":"org.toneferry.spike.local-file","manifestVersion":1,)"
        R"("permissions":{"localMedia":true},"signer":{"keyId":"toneferry.spike.test-only"},"version":"0.0.1"})";
    const BundleView nextVersion{kNextManifest, kNextManifest, bundle.pluginId_, kEyId, payload};
    const auto       samePublisherUpgrade  = sign(nextVersion, signer);
    const auto       otherPublisherUpgrade = sign(nextVersion, unrelated);
    if (!samePublisherUpgrade || !otherPublisherUpgrade)
    {
        std::cerr << "Signing the upgrade fixtures failed\n";
        return EXIT_FAILURE;
    }
    const std::array<PublicKey, 2>        bothTrusted{signer.publicKey_, unrelated.publicKey_};
    const std::array<PublisherBinding, 1> installedPin{{{bundle.pluginId_, signer.publicKey_, false}}};
    const std::array<PublisherBinding, 1> officialPin{{{bundle.pluginId_, signer.publicKey_, true}}};
    expect(verify(nextVersion, &*samePublisherUpgrade, bothTrusted, installedPin) == TrustState::Trusted,
           "upgrade signed by the original publisher", passed);
    expect(verify(nextVersion, &*otherPublisherUpgrade, bothTrusted) == TrustState::Trusted,
           "valid signature from another trusted publisher before plugin binding policy", passed);
    expect(verify(nextVersion, &*otherPublisherUpgrade, bothTrusted, installedPin) == TrustState::Rejected,
           "higher-version replacement by a different trusted publisher", passed);
    expect(verify(nextVersion, &*otherPublisherUpgrade, trustedKeys, installedPin) == TrustState::Rejected,
           "higher-version replacement by an unknown publisher", passed);
    expect(verify(bundle, &*signatureWithDifferentKey, bothTrusted, officialPin) == TrustState::Rejected,
           "first installation with a reserved official ID and different public key", passed);
    expect(verify(bundle, &*signature, trustedKeys, officialPin) == TrustState::Trusted,
           "official ID signed by its pinned trusted key", passed);
    expect(verify(bundle, &*signature, {}, officialPin) == TrustState::Rejected,
           "official ID must not fall back to user confirmation if its key is not trusted", passed);

    const std::array reversed{payload[1], payload[0]};
    auto             candidate = bundle;
    candidate.payload_         = reversed;
    expect(verifyFixture(candidate) == TrustState::Trusted, "changed payload enumeration order", passed);

    candidate              = bundle;
    auto rawWithWhitespace = std::string{kRawManifest};
    rawWithWhitespace.push_back('\n');
    candidate.rawManifest_ = rawWithWhitespace;
    expect(verifyFixture(candidate) == TrustState::Rejected, "raw manifest whitespace change", passed);

    candidate                    = bundle;
    candidate.canonicalManifest_ = "{}";
    expect(verifyFixture(candidate) == TrustState::Rejected, "changed canonical manifest", passed);

    candidate                = bundle;
    candidate.manifestKeyId_ = "other-signer";
    expect(verifyFixture(candidate) == TrustState::Rejected, "Manifest and signature key ID mismatch", passed);

    auto edited         = payload;
    edited[1].contents_ = "export default {};";
    rejectPayload(edited, "changed payload content");
    edited          = payload;
    edited[1].path_ = "alternate.js";
    rejectPayload(edited, "renamed payload");
    edited[1] = edited[0];
    rejectPayload(edited, "duplicate payload path");
    rejectPayload(std::span{payload}.first(1), "missing payload file");
    const std::array extended{
        payload[0], payload[1], Payload{"extra.js", "export default {};"}
    };
    rejectPayload(extended, "additional payload file");

    auto damaged            = *signature;
    damaged.bytes_.front() ^= 1;
    expect(verify(bundle, &damaged, trustedKeys) == TrustState::Rejected, "modified signature", passed);

    damaged                       = *signature;
    damaged.publicKeyFingerprint_ = "sha256:wrong";
    expect(verify(bundle, &damaged, trustedKeys) == TrustState::Rejected, "modified public-key fingerprint", passed);

    damaged                       = *signature;
    damaged.publicKey_            = unrelated.publicKey_;
    damaged.publicKeyFingerprint_ = fingerprint(unrelated.publicKey_);
    expect(verify(bundle, &damaged, trustedKeys) == TrustState::Rejected,
           "swapped public key and matching fingerprint with the original signature", passed);

    damaged        = *signature;
    damaged.keyId_ = "unknown-signer";
    expect(verify(bundle, &damaged, trustedKeys) == TrustState::Rejected, "modified signature key ID", passed);

    damaged = *signature;
    ++damaged.version_;
    expect(verify(bundle, &damaged, trustedKeys) == TrustState::Rejected, "unsupported signature version", passed);
    damaged            = *signature;
    damaged.algorithm_ = "unsupported";
    expect(verify(bundle, &damaged, trustedKeys) == TrustState::Rejected, "unsupported signature algorithm", passed);
    damaged       = *signature;
    damaged.hash_ = "unsupported";
    expect(verify(bundle, &damaged, trustedKeys) == TrustState::Rejected, "unsupported hash algorithm", passed);

    if (!passed)
    {
        return EXIT_FAILURE;
    }
    std::cout << "Ed25519 fixture verified: integrity, publisher trust and plugin key binding checked\n";
    return EXIT_SUCCESS;
}
