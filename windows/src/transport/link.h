#pragma once

#include "protocol/bytes.h"

#include <functional>

namespace puffy {

/// A connection that carries Lorax frames. Port of PuffyKit's Link.swift.
class Link {
public:
    using ReplyHandler = std::function<void(const Bytes& frame)>;
    using DropHandler = std::function<void()>;

    virtual ~Link() = default;

    /// Blocks until the link is ready or throws. Handlers may be called on any thread.
    virtual void open(ReplyHandler onReply, DropHandler onDrop) = 0;
    virtual void send(const Bytes& frame) = 0;
    /// No handler is called once this returns.
    virtual void close() = 0;
};

}  // namespace puffy
