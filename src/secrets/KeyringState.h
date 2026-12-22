#pragma once
namespace putgd {
// Whether the desktop's default keyring says it is locked. A read-only question: it never starts
// a keyring and never opens an unlock prompt. False when there is no keyring to ask.
bool defaultKeyringLocked();
// Whether the keyring that holds put.gd's own logins is locked: on KDE that is KWallet's, also where another one is the desktop's default.
bool loginKeyringLocked();
}
