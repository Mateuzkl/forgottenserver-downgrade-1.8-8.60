// Copyright 2023 The Forgotten Server Authors. All rights reserved.
// Use of this source code is governed by the GPL-2.0 License that can be found in the LICENSE file.

#ifndef FS_BLOODCLIENT_H
#define FS_BLOODCLIENT_H

#include <cstdint>
#include <string_view>

// Astra Client Blood is a native client written in the Blood language. It speaks the protocol of
// AstraClient, signature included, and only adds its name and its version after the capabilities.
namespace BloodClient {

inline constexpr std::string_view LOGIN_MARKER = "BloodClient";
inline constexpr std::string_view REQUIRED_MESSAGE = "This server requires Astra Client Blood.";

// A client that does not say its name has version 0. The name alone proves nothing: it counts only
// after a valid AstraClient signature.
inline constexpr uint16_t identify(bool hasAstraSignature, uint16_t version)
{
	return hasAstraSignature ? version : 0;
}

} // namespace BloodClient

#endif // FS_BLOODCLIENT_H
