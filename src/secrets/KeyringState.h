#pragma once
namespace putgd {
// Whether the desktop's default keyring says it is locked. A read-only question: it never starts
// a keyring and never opens an unlock prompt. False when there is no keyring to ask.
bool defaultKeyringLocked();
}
