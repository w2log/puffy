#include "transfer/transfer.h"

#include "protocol/lorax.h"

#include <windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <stdexcept>

namespace puffy::transfer {

namespace {

constexpr size_t coordinateSize = 32;
constexpr size_t tagSize = 16;
constexpr size_t gcmNonceSize = 12;

void check(NTSTATUS status, const char* what) {
    if (!BCRYPT_SUCCESS(status)) throw std::runtime_error(what);
}

BCRYPT_ALG_HANDLE ecdh() {
    static const BCRYPT_ALG_HANDLE handle = [] {
        BCRYPT_ALG_HANDLE out = nullptr;
        check(BCryptOpenAlgorithmProvider(&out, BCRYPT_ECDH_P256_ALGORITHM, nullptr, 0), "No P-256 on this PC.");
        return out;
    }();
    return handle;
}

BCRYPT_ALG_HANDLE aesGcm() {
    static const BCRYPT_ALG_HANDLE handle = [] {
        BCRYPT_ALG_HANDLE out = nullptr;
        check(BCryptOpenAlgorithmProvider(&out, BCRYPT_AES_ALGORITHM, nullptr, 0), "No AES on this PC.");
        check(BCryptSetProperty(out, BCRYPT_CHAINING_MODE, reinterpret_cast<PUCHAR>(const_cast<wchar_t*>(BCRYPT_CHAIN_MODE_GCM)),
                                sizeof(BCRYPT_CHAIN_MODE_GCM), 0),
              "No AES-GCM on this PC.");
        return out;
    }();
    return handle;
}

struct KeyHandle {
    BCRYPT_KEY_HANDLE handle = nullptr;
    ~KeyHandle() {
        if (handle) BCryptDestroyKey(handle);
    }
};

// Our 65-byte keys to BCrypt's blob: a header, then x and y.
Bytes publicBlob(const Bytes& key) {
    if (key.size() != publicKeySize || key[0] != 4) throw std::runtime_error("Not a P-256 public key.");
    BCRYPT_ECCKEY_BLOB header{BCRYPT_ECDH_PUBLIC_P256_MAGIC, coordinateSize};
    Bytes blob(sizeof(header));
    std::memcpy(blob.data(), &header, sizeof(header));
    blob.insert(blob.end(), key.begin() + 1, key.end());
    return blob;
}

Bytes concat(std::initializer_list<const Bytes*> parts) {
    Bytes out;
    for (const auto* part : parts) out.insert(out.end(), part->begin(), part->end());
    return out;
}

Bytes text(const char* label) { return Bytes(label, label + std::strlen(label)); }

Bytes message(Type type, std::initializer_list<const Bytes*> parts = {}) {
    Bytes out{static_cast<uint8_t>(type)};
    for (const auto* part : parts) out.insert(out.end(), part->begin(), part->end());
    return out;
}

Bytes slice(const Bytes& data, size_t from, size_t count) {
    return Bytes(data.begin() + static_cast<ptrdiff_t>(from), data.begin() + static_cast<ptrdiff_t>(from + count));
}

std::string shortened(const std::string& name) {
    if (name.size() <= maxNameBytes) return name;
    size_t end = maxNameBytes;
    while (end > 0 && (static_cast<uint8_t>(name[end]) & 0xC0) == 0x80) --end;
    return name.substr(0, end);
}

}  // namespace

std::vector<Bytes> fragments(const Bytes& message, size_t packetSize) {
    const size_t room = packetSize > 1 ? packetSize - 1 : 1;
    std::vector<Bytes> out;
    size_t offset = 0;
    do {
        const size_t count = std::min(room, message.size() - offset);
        Bytes piece{static_cast<uint8_t>(offset + count == message.size() ? 0x80 : 0)};
        piece.insert(piece.end(), message.begin() + static_cast<ptrdiff_t>(offset),
                     message.begin() + static_cast<ptrdiff_t>(offset + count));
        out.push_back(std::move(piece));
        offset += count;
    } while (offset < message.size());
    return out;
}

std::optional<Bytes> Assembler::add(const Bytes& fragment) {
    if (fragment.empty()) return std::nullopt;
    if (buffer_.size() + fragment.size() - 1 > maxMessage) {
        buffer_.clear();
        throw std::runtime_error("The message is too long.");
    }
    buffer_.insert(buffer_.end(), fragment.begin() + 1, fragment.end());
    if (!(fragment[0] & 0x80)) return std::nullopt;
    Bytes whole;
    whole.swap(buffer_);
    return whole;
}

Bytes randomBytes(size_t count) {
    Bytes out(count);
    check(BCryptGenRandom(nullptr, out.data(), static_cast<ULONG>(count), BCRYPT_USE_SYSTEM_PREFERRED_RNG),
          "No random numbers.");
    return out;
}

KeyPair KeyPair::generate() {
    KeyPair pair;
    BCRYPT_KEY_HANDLE handle = nullptr;
    check(BCryptGenerateKeyPair(ecdh(), &handle, 256, 0), "Couldn't make a key.");
    pair.handle_ = handle;
    check(BCryptFinalizeKeyPair(handle, 0), "Couldn't make a key.");
    Bytes blob(sizeof(BCRYPT_ECCKEY_BLOB) + 2 * coordinateSize);
    ULONG written = 0;
    check(BCryptExportKey(handle, nullptr, BCRYPT_ECCPUBLIC_BLOB, blob.data(), static_cast<ULONG>(blob.size()), &written, 0),
          "Couldn't read the key.");
    pair.public_ = {4};
    pair.public_.insert(pair.public_.end(), blob.begin() + sizeof(BCRYPT_ECCKEY_BLOB), blob.end());
    return pair;
}

KeyPair KeyPair::fromPrivate(const Bytes& publicKey, const Bytes& privateScalar) {
    if (privateScalar.size() != coordinateSize) throw std::runtime_error("Not a P-256 private key.");
    Bytes blob = publicBlob(publicKey);
    BCRYPT_ECCKEY_BLOB header{BCRYPT_ECDH_PRIVATE_P256_MAGIC, coordinateSize};
    std::memcpy(blob.data(), &header, sizeof(header));
    blob.insert(blob.end(), privateScalar.begin(), privateScalar.end());
    KeyPair pair;
    BCRYPT_KEY_HANDLE handle = nullptr;
    check(BCryptImportKeyPair(ecdh(), nullptr, BCRYPT_ECCPRIVATE_BLOB, &handle, blob.data(), static_cast<ULONG>(blob.size()), 0),
          "Couldn't load the key.");
    pair.handle_ = handle;
    pair.public_ = publicKey;
    return pair;
}

KeyPair::KeyPair(KeyPair&& other) noexcept : handle_(other.handle_), public_(std::move(other.public_)) {
    other.handle_ = nullptr;
}

KeyPair& KeyPair::operator=(KeyPair&& other) noexcept {
    std::swap(handle_, other.handle_);
    std::swap(public_, other.public_);
    return *this;
}

KeyPair::~KeyPair() {
    if (handle_) BCryptDestroyKey(static_cast<BCRYPT_KEY_HANDLE>(handle_));
}

Bytes KeyPair::agree(const Bytes& peerPublicKey) const {
    const Bytes blob = publicBlob(peerPublicKey);
    KeyHandle peer;
    // BCrypt checks that the point is on the curve.
    check(BCryptImportKeyPair(ecdh(), nullptr, BCRYPT_ECCPUBLIC_BLOB, &peer.handle, const_cast<uint8_t*>(blob.data()),
                              static_cast<ULONG>(blob.size()), 0),
          "The other key isn't valid.");
    BCRYPT_SECRET_HANDLE secret = nullptr;
    check(BCryptSecretAgreement(static_cast<BCRYPT_KEY_HANDLE>(handle_), peer.handle, &secret, 0),
          "Couldn't agree on a key.");
    Bytes out(coordinateSize);
    ULONG written = 0;
    const NTSTATUS status = BCryptDeriveKey(secret, BCRYPT_KDF_RAW_SECRET, nullptr, out.data(),
                                            static_cast<ULONG>(out.size()), &written, 0);
    BCryptDestroySecret(secret);
    check(status, "Couldn't agree on a key.");
    // BCrypt gives it little-endian.
    std::reverse(out.begin(), out.end());
    return out;
}

Bytes commitment(const Bytes& phonePublicKey, const Bytes& phoneNonce) {
    const Bytes label = text("puffy commit");
    return lorax::sha256(concat({&label, &phonePublicKey, &phoneNonce}));
}

Secrets derive(
    const Bytes& sharedSecret, const Bytes& pcPublicKey, const Bytes& phonePublicKey, const Bytes& pcNonce,
    const Bytes& phoneNonce, Direction direction) {
    const Bytes context = text(direction == Direction::toPC ? "puffy transfer 1" : "puffy transfer 1 to phone");
    const Bytes transcript = concat({&context, &pcPublicKey, &phonePublicKey, &pcNonce, &phoneNonce});
    const Bytes keyLabel = text("puffy key");
    const Bytes codeLabel = text("puffy code");
    Secrets out;
    out.key = lorax::sha256(concat({&keyLabel, &sharedSecret, &transcript}));
    const Bytes codeHash = lorax::sha256(concat({&codeLabel, &sharedSecret, &transcript}));
    const uint32_t number = static_cast<uint32_t>(codeHash[0]) << 24 | static_cast<uint32_t>(codeHash[1]) << 16 |
                            static_cast<uint32_t>(codeHash[2]) << 8 | codeHash[3];
    char digits[8];
    std::snprintf(digits, sizeof(digits), "%04u", number % 10000);
    out.code = digits;
    return out;
}

namespace {

void gcm(const Bytes& key, BCRYPT_KEY_HANDLE& handle) {
    check(BCryptGenerateSymmetricKey(aesGcm(), &handle, nullptr, 0, const_cast<uint8_t*>(key.data()),
                                     static_cast<ULONG>(key.size()), 0),
          "Couldn't load the key.");
}

}  // namespace

Bytes seal(const Bytes& key, const Bytes& plain) {
    KeyHandle handle;
    gcm(key, handle.handle);
    uint8_t nonce[gcmNonceSize] = {};
    uint8_t tag[tagSize] = {};
    BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO info;
    BCRYPT_INIT_AUTH_MODE_INFO(info);
    info.pbNonce = nonce;
    info.cbNonce = gcmNonceSize;
    info.pbTag = tag;
    info.cbTag = tagSize;
    Bytes out(plain.size());
    ULONG written = 0;
    check(BCryptEncrypt(handle.handle, const_cast<uint8_t*>(plain.data()), static_cast<ULONG>(plain.size()), &info,
                        nullptr, 0, out.data(), static_cast<ULONG>(out.size()), &written, 0),
          "Couldn't encrypt.");
    out.insert(out.end(), tag, tag + tagSize);
    return out;
}

std::optional<Bytes> open(const Bytes& key, const Bytes& sealed) {
    if (sealed.size() <= tagSize || key.size() != 32) return std::nullopt;
    KeyHandle handle;
    gcm(key, handle.handle);
    uint8_t nonce[gcmNonceSize] = {};
    Bytes tag(sealed.end() - tagSize, sealed.end());
    BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO info;
    BCRYPT_INIT_AUTH_MODE_INFO(info);
    info.pbNonce = nonce;
    info.cbNonce = gcmNonceSize;
    info.pbTag = tag.data();
    info.cbTag = tagSize;
    const ULONG length = static_cast<ULONG>(sealed.size() - tagSize);
    Bytes out(length);
    ULONG written = 0;
    const NTSTATUS status = BCryptDecrypt(handle.handle, const_cast<uint8_t*>(sealed.data()), length, &info, nullptr,
                                          0, out.data(), length, &written, 0);
    if (!BCRYPT_SUCCESS(status)) return std::nullopt;
    return out;
}

void Receiver::useKeys(KeyPair keys, Bytes nonce) {
    keys_ = std::make_unique<KeyPair>(std::move(keys));
    nonce_ = std::move(nonce);
}

Bytes Receiver::start(const std::string& pcName) {
    if (!keys_) keys_ = std::make_unique<KeyPair>(KeyPair::generate());
    if (nonce_.size() != nonceSize) nonce_ = randomBytes(nonceSize);
    phonePublic_.clear();
    phoneCommitment_.clear();
    secrets_ = {};
    payload_.clear();
    problem_.clear();
    state_ = State::waitingForKey;
    const Bytes versionByte{version};
    const std::string name = shortened(pcName);
    const Bytes nameBytes(name.begin(), name.end());
    return message(Type::hello, {&versionByte, &keys_->publicKey(), &nameBytes});
}

void Receiver::fail(std::string problem) {
    state_ = State::failed;
    problem_ = std::move(problem);
    secrets_ = {};
    keys_.reset();
    nonce_.clear();
}

std::optional<Bytes> Receiver::handle(const Bytes& received) {
    if (received.empty() || state_ == State::failed || state_ == State::received) return std::nullopt;
    const auto type = static_cast<Type>(received[0]);
    if (type == Type::cancelled) {
        fail("Sending was cancelled on the phone.");
        return std::nullopt;
    }
    if (type == Type::busy) {
        fail("The phone is already sending to another PC.");
        return std::nullopt;
    }
    if (state_ == State::waitingForKey && type == Type::key) {
        if (received.size() < 2 || received[1] != version) {
            fail("Puffy on the phone and on this PC need the same version. Update both.");
            return std::nullopt;
        }
        if (received.size() != 2 + publicKeySize + 32) {
            fail("The phone sent something unexpected. Try again.");
            return std::nullopt;
        }
        phonePublic_ = slice(received, 2, publicKeySize);
        phoneCommitment_ = slice(received, 2 + publicKeySize, 32);
        state_ = State::waitingForReveal;
        return message(Type::nonce, {&nonce_});
    }
    if (state_ == State::waitingForReveal && type == Type::reveal) {
        if (received.size() != 1 + nonceSize) {
            fail("The phone sent something unexpected. Try again.");
            return std::nullopt;
        }
        const Bytes phoneNonce = slice(received, 1, nonceSize);
        if (commitment(phonePublic_, phoneNonce) != phoneCommitment_) {
            fail("The phone's answer didn't check out. Try again.");
            return std::nullopt;
        }
        try {
            const Bytes secret = keys_->agree(phonePublic_);
            secrets_ = derive(secret, keys_->publicKey(), phonePublic_, nonce_, phoneNonce);
        } catch (const std::exception&) {
            fail("The phone's key isn't valid. Try again.");
            return std::nullopt;
        }
        state_ = State::waitingForSend;
        return std::nullopt;
    }
    if (state_ == State::waitingForSend && type == Type::payload) {
        auto plain = open(secrets_.key, slice(received, 1, received.size() - 1));
        if (!plain) {
            fail("The profiles couldn't be read. Try again.");
            return std::nullopt;
        }
        payload_ = std::move(*plain);
        state_ = State::received;
        // Keys are for one use.
        keys_.reset();
        nonce_.clear();
        return std::nullopt;
    }
    fail("The phone sent something unexpected. Try again.");
    return std::nullopt;
}

Bytes Receiver::done(int kept) const {
    return {static_cast<uint8_t>(Type::done), static_cast<uint8_t>(std::clamp(kept, 0, 255))};
}

Bytes Receiver::cancel() const { return {static_cast<uint8_t>(Type::cancel)}; }

Sender::Sender(Bytes plain) : plain_(std::move(plain)) {}

void Sender::useKeys(KeyPair keys, Bytes nonce) {
    keys_ = std::make_unique<KeyPair>(std::move(keys));
    nonce_ = std::move(nonce);
}

std::optional<Bytes> Sender::handle(const Bytes& received) {
    if (received.empty()) return std::nullopt;
    const auto type = static_cast<Type>(received[0]);
    if (type == Type::cancel) {
        state_ = State::failed;
        return std::nullopt;
    }
    if (type == Type::hello) {
        if (state_ != State::waitingForHello) return Bytes{static_cast<uint8_t>(Type::busy)};
        if (received.size() < 2 + publicKeySize || received[1] != version) {
            state_ = State::failed;
            return std::nullopt;
        }
        pcPublic_ = slice(received, 2, publicKeySize);
        pcName_.assign(received.begin() + 2 + publicKeySize, received.end());
        if (!keys_) keys_ = std::make_unique<KeyPair>(KeyPair::generate());
        if (nonce_.size() != nonceSize) nonce_ = randomBytes(nonceSize);
        const Bytes versionByte{version};
        const Bytes promise = commitment(keys_->publicKey(), nonce_);
        state_ = State::waitingForNonce;
        return message(Type::key, {&versionByte, &keys_->publicKey(), &promise});
    }
    if (type == Type::nonce && state_ == State::waitingForNonce && received.size() == 1 + nonceSize) {
        const Bytes pcNonce = slice(received, 1, nonceSize);
        try {
            secrets_ = derive(keys_->agree(pcPublic_), pcPublic_, keys_->publicKey(), pcNonce, nonce_);
        } catch (const std::exception&) {
            state_ = State::failed;
            return std::nullopt;
        }
        state_ = State::waitingForSend;
        return message(Type::reveal, {&nonce_});
    }
    if (type == Type::done && state_ == State::sent && received.size() == 2) {
        kept_ = received[1];
        state_ = State::finished;
        return std::nullopt;
    }
    state_ = State::failed;
    return std::nullopt;
}

Bytes Sender::send() {
    if (state_ != State::waitingForSend) throw std::logic_error("Not ready to send.");
    const Bytes sealed = seal(secrets_.key, plain_);
    state_ = State::sent;
    return message(Type::payload, {&sealed});
}

PcSender::PcSender(Bytes plain) : plain_(std::move(plain)) {}

void PcSender::useKeys(KeyPair keys, Bytes nonce) {
    keys_ = std::make_unique<KeyPair>(std::move(keys));
    nonce_ = std::move(nonce);
}

Bytes PcSender::start(const std::string& pcName) {
    if (!keys_) keys_ = std::make_unique<KeyPair>(KeyPair::generate());
    if (nonce_.size() != nonceSize) nonce_ = randomBytes(nonceSize);
    phonePublic_.clear();
    phoneCommitment_.clear();
    secrets_ = {};
    kept_ = 0;
    problem_.clear();
    state_ = State::waitingForKey;
    const Bytes versionByte{version};
    const std::string name = shortened(pcName);
    const Bytes nameBytes(name.begin(), name.end());
    return message(Type::offer, {&versionByte, &keys_->publicKey(), &nameBytes});
}

void PcSender::fail(std::string problem) {
    state_ = State::failed;
    problem_ = std::move(problem);
    secrets_ = {};
    keys_.reset();
    nonce_.clear();
}

std::optional<Bytes> PcSender::handle(const Bytes& received) {
    if (received.empty() || state_ == State::failed || state_ == State::finished) return std::nullopt;
    const auto type = static_cast<Type>(received[0]);
    if (type == Type::cancelled) {
        fail(state_ == State::sent ? "Not kept on the phone." : "Cancelled on the phone.");
        return std::nullopt;
    }
    if (type == Type::busy) {
        fail("The phone is already getting profiles from another PC.");
        return std::nullopt;
    }
    if (state_ == State::waitingForKey && type == Type::key) {
        if (received.size() < 2 || received[1] != version) {
            fail("Puffy on the phone and on this PC need the same version. Update both.");
            return std::nullopt;
        }
        if (received.size() != 2 + publicKeySize + 32) {
            fail("The phone sent something unexpected. Try again.");
            return std::nullopt;
        }
        phonePublic_ = slice(received, 2, publicKeySize);
        phoneCommitment_ = slice(received, 2 + publicKeySize, 32);
        state_ = State::waitingForReveal;
        return message(Type::nonce, {&nonce_});
    }
    if (state_ == State::waitingForReveal && type == Type::reveal) {
        if (received.size() != 1 + nonceSize) {
            fail("The phone sent something unexpected. Try again.");
            return std::nullopt;
        }
        const Bytes phoneNonce = slice(received, 1, nonceSize);
        if (commitment(phonePublic_, phoneNonce) != phoneCommitment_) {
            fail("The phone's answer didn't check out. Try again.");
            return std::nullopt;
        }
        try {
            const Bytes secret = keys_->agree(phonePublic_);
            secrets_ = derive(secret, keys_->publicKey(), phonePublic_, nonce_, phoneNonce, Direction::toPhone);
        } catch (const std::exception&) {
            fail("The phone's key isn't valid. Try again.");
            return std::nullopt;
        }
        state_ = State::waitingForSend;
        return std::nullopt;
    }
    if (state_ == State::sent && type == Type::kept && received.size() == 2) {
        kept_ = received[1];
        state_ = State::finished;
        return std::nullopt;
    }
    fail("The phone sent something unexpected. Try again.");
    return std::nullopt;
}

Bytes PcSender::send() {
    if (state_ != State::waitingForSend) throw std::logic_error("Not ready to send.");
    const Bytes sealed = seal(secrets_.key, plain_);
    state_ = State::sent;
    // Keys are for one use.
    secrets_.key.clear();
    keys_.reset();
    nonce_.clear();
    return message(Type::profiles, {&sealed});
}

Bytes PcSender::cancel() const { return {static_cast<uint8_t>(Type::cancel)}; }

void PhoneReceiver::useKeys(KeyPair keys, Bytes nonce) {
    keys_ = std::make_unique<KeyPair>(std::move(keys));
    nonce_ = std::move(nonce);
}

std::optional<Bytes> PhoneReceiver::handle(const Bytes& received) {
    if (received.empty()) return std::nullopt;
    const auto type = static_cast<Type>(received[0]);
    if (type == Type::cancel) {
        state_ = State::failed;
        return std::nullopt;
    }
    if (type == Type::offer) {
        if (state_ != State::waitingForOffer) return Bytes{static_cast<uint8_t>(Type::busy)};
        if (received.size() < 2 + publicKeySize || received[1] != version) {
            state_ = State::failed;
            return std::nullopt;
        }
        pcPublic_ = slice(received, 2, publicKeySize);
        pcName_.assign(received.begin() + 2 + publicKeySize, received.end());
        if (!keys_) keys_ = std::make_unique<KeyPair>(KeyPair::generate());
        if (nonce_.size() != nonceSize) nonce_ = randomBytes(nonceSize);
        const Bytes versionByte{version};
        const Bytes promise = commitment(keys_->publicKey(), nonce_);
        state_ = State::waitingForNonce;
        return message(Type::key, {&versionByte, &keys_->publicKey(), &promise});
    }
    if (type == Type::nonce && state_ == State::waitingForNonce && received.size() == 1 + nonceSize) {
        const Bytes pcNonce = slice(received, 1, nonceSize);
        try {
            secrets_ = derive(keys_->agree(pcPublic_), pcPublic_, keys_->publicKey(), pcNonce, nonce_, Direction::toPhone);
        } catch (const std::exception&) {
            state_ = State::failed;
            return std::nullopt;
        }
        state_ = State::waitingForProfiles;
        return message(Type::reveal, {&nonce_});
    }
    if (type == Type::profiles && state_ == State::waitingForProfiles) {
        auto plain = open(secrets_.key, slice(received, 1, received.size() - 1));
        if (!plain) {
            state_ = State::failed;
            return std::nullopt;
        }
        payload_ = std::move(*plain);
        state_ = State::received;
        return std::nullopt;
    }
    state_ = State::failed;
    return std::nullopt;
}

Bytes PhoneReceiver::done(int kept) {
    state_ = State::finished;
    return {static_cast<uint8_t>(Type::kept), static_cast<uint8_t>(std::clamp(kept, 0, 255))};
}

}  // namespace puffy::transfer
