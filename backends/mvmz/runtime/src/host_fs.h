#pragma once

#include "host_iface.h"
#include <string>

// Host (SDL2) implementation of the host_iface, serving files from the
// game directory. Handles .rpgmv* decryption (16-byte header strip + XOR)
// before returning data.

namespace host {
namespace hostimpl {

void setGameRoot(const std::string &root);
const std::string &gameRoot();

} // namespace hostimpl
} // namespace host
