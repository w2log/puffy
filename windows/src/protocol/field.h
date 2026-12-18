#pragma once

#include "protocol/bytes.h"
#include "protocol/models.h"

#include <functional>

/// A value on the device, by path. Port of PuffyKit's Field.swift.
namespace puffy {

template <class T>
struct Field {
    std::string path;
    std::function<std::optional<T>(const Bytes&)> decode;
    std::function<Bytes(const T&)> encode;
};

Field<float> floatField(std::string path);
Field<std::string> textField(std::string path);
Field<Bytes> bytesField(std::string path);
Field<LightColor> colorField(std::string path);
Field<ModeCommand> modeField(std::string path);

template <class T>
Field<T> integerField(std::string path) {
    return Field<T>{
        std::move(path),
        [](const Bytes& data) { return readLittleEndian<T>(data); },
        [](const T& value) { return littleEndian(value); },
    };
}

}  // namespace puffy
