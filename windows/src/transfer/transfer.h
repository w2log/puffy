#pragma once

#include "protocol/bytes.h"

#include <memory>
#include <optional>
#include <string>
#include <vector>

// Moving saved profiles between Puffy on iPhone and the PC, over Bluetooth with no pairing.
// Mirrors PuffyKit's Transfer.swift; both must agree byte for byte.
//
// The iPhone is always the one that advertises, and only while its screen for it is open:
// `serviceId` for Send to PC, `toPhoneServiceId` for Get from PC. The PC connects, writes
// to `request` and gets answers as notifications on `reply`.
//
// iPhone to PC:
//
//   PC     hello:    version, PC public key, PC name
//   iPhone key:      version, iPhone public key, commitment to its nonce
//   PC     nonce:    PC nonce
//   iPhone reveal:   iPhone nonce, which must match the commitment
//   (both show the 4-digit code; the person taps Send on the iPhone)
//   iPhone payload:  the profiles, encrypted
//   PC     done:     how many it kept
//
// PC to iPhone, the same steps with the roles of the payload swapped:
//
//   PC     offer:    version, PC public key, PC name
//   iPhone key, PC nonce, iPhone reveal, as above
//   (both show the 4-digit code; the person clicks Send on the PC)
//   PC     profiles: the profiles, encrypted
//   (the iPhone lists them; nothing is kept until the person taps Keep there too)
//   iPhone kept:     how many it kept, or cancelled
//
// The iPhone commits to its nonce before it sees the PC's, so someone in between can't
// choose keys until the codes match. The direction is part of the transcript the key and
// code come from, so nothing from one direction opens in the other.
namespace puffy::transfer {

inline constexpr uint8_t version = 1;
inline constexpr const char* serviceId = "1B278041-5E34-4326-8509-5B72888E0ABF";
inline constexpr const char* toPhoneServiceId = "9290B69E-EF66-4753-84E2-859B683525A0";
inline constexpr const char* requestId = "576B8796-86C9-4941-B3DF-5FC11089633A";
inline constexpr const char* replyId = "8E7B3746-B8E1-4A36-A5D4-C3A2D90F2991";

inline constexpr size_t publicKeySize = 65;
inline constexpr size_t nonceSize = 16;
inline constexpr size_t maxNameBytes = 40;
inline constexpr size_t maxMessage = 256 * 1024;

enum class Type : uint8_t {
    hello = 0x01,
    nonce = 0x02,
    done = 0x03,
    cancel = 0x04,
    offer = 0x05,
    profiles = 0x06,
    key = 0x81,
    reveal = 0x82,
    payload = 0x83,
    cancelled = 0x84,
    busy = 0x85,
    kept = 0x86,
};

// Bound into the key and the code.
enum class Direction { toPC, toPhone };

// Every write and notification starts with a byte that is 0x80 on the last piece of a message,
// so messages can be longer than one packet.
std::vector<Bytes> fragments(const Bytes& message, size_t packetSize);

class Assembler {
public:
    std::optional<Bytes> add(const Bytes& fragment);
    void reset() { buffer_.clear(); }

private:
    Bytes buffer_;
};

Bytes randomBytes(size_t count);

class KeyPair {
public:
    static KeyPair generate();
    static KeyPair fromPrivate(const Bytes& publicKey, const Bytes& privateScalar);

    KeyPair(KeyPair&&) noexcept;
    KeyPair& operator=(KeyPair&&) noexcept;
    ~KeyPair();

    // Uncompressed, 65 bytes starting with 4.
    const Bytes& publicKey() const { return public_; }
    // The shared x coordinate, big-endian. Throws for a key that isn't on the curve.
    Bytes agree(const Bytes& peerPublicKey) const;

private:
    KeyPair() = default;
    void* handle_ = nullptr;
    Bytes public_;
};

Bytes commitment(const Bytes& phonePublicKey, const Bytes& phoneNonce);

struct Secrets {
    Bytes key;
    std::string code;
};

Secrets derive(
    const Bytes& sharedSecret, const Bytes& pcPublicKey, const Bytes& phonePublicKey, const Bytes& pcNonce,
    const Bytes& phoneNonce, Direction direction = Direction::toPC);

// Ciphertext followed by the 16-byte tag. The nonce is zero, which is fine for a key used once.
Bytes seal(const Bytes& key, const Bytes& plain);
std::optional<Bytes> open(const Bytes& key, const Bytes& sealed);

class Receiver {
public:
    enum class State { waitingForKey, waitingForReveal, waitingForSend, received, failed };

    Bytes start(const std::string& pcName);
    std::optional<Bytes> handle(const Bytes& message);
    Bytes done(int kept) const;
    Bytes cancel() const;

    State state() const { return state_; }
    const std::string& code() const { return secrets_.code; }
    const Bytes& payload() const { return payload_; }
    const std::string& problem() const { return problem_; }

    void useKeys(KeyPair keys, Bytes nonce);

private:
    void fail(std::string problem);

    std::unique_ptr<KeyPair> keys_;
    Bytes nonce_;
    Bytes phonePublic_;
    Bytes phoneCommitment_;
    Secrets secrets_;
    Bytes payload_;
    State state_ = State::failed;
    std::string problem_;
};

// The iPhone's side, for tests.
class Sender {
public:
    enum class State { waitingForHello, waitingForNonce, waitingForSend, sent, finished, failed };

    explicit Sender(Bytes plain);
    std::optional<Bytes> handle(const Bytes& message);
    Bytes send();

    State state() const { return state_; }
    const std::string& code() const { return secrets_.code; }
    const std::string& pcName() const { return pcName_; }
    int kept() const { return kept_; }

    void useKeys(KeyPair keys, Bytes nonce);

private:
    Bytes plain_;
    std::unique_ptr<KeyPair> keys_;
    Bytes nonce_;
    Bytes pcPublic_;
    Secrets secrets_;
    std::string pcName_;
    int kept_ = 0;
    State state_ = State::waitingForHello;
};

class PcSender {
public:
    enum class State { waitingForKey, waitingForReveal, waitingForSend, sent, finished, failed };

    explicit PcSender(Bytes plain);

    Bytes start(const std::string& pcName);
    std::optional<Bytes> handle(const Bytes& message);
    Bytes send();
    Bytes cancel() const;

    State state() const { return state_; }
    const std::string& code() const { return secrets_.code; }
    int kept() const { return kept_; }
    const std::string& problem() const { return problem_; }

    void useKeys(KeyPair keys, Bytes nonce);

private:
    void fail(std::string problem);

    Bytes plain_;
    std::unique_ptr<KeyPair> keys_;
    Bytes nonce_;
    Bytes phonePublic_;
    Bytes phoneCommitment_;
    Secrets secrets_;
    int kept_ = 0;
    State state_ = State::failed;
    std::string problem_;
};

class PhoneReceiver {
public:
    enum class State { waitingForOffer, waitingForNonce, waitingForProfiles, received, finished, failed };

    std::optional<Bytes> handle(const Bytes& message);
    Bytes done(int kept);

    State state() const { return state_; }
    const std::string& code() const { return secrets_.code; }
    const std::string& pcName() const { return pcName_; }
    const Bytes& payload() const { return payload_; }

    void useKeys(KeyPair keys, Bytes nonce);

private:
    std::unique_ptr<KeyPair> keys_;
    Bytes nonce_;
    Bytes pcPublic_;
    Secrets secrets_;
    std::string pcName_;
    Bytes payload_;
    State state_ = State::waitingForOffer;
};

}  // namespace puffy::transfer
