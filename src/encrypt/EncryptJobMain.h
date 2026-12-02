#pragma once
// putgd-cli --encrypt-job (#2079, #2179): the resident's encrypting and page-building helper, so
// the resident itself never maps libcrypto. One JSON request on standard input (at most 512 KiB;
// a request that isn't a page's at most 64 KiB):
//  a file  {input, bytes, name, type, form ("inline" or "split"), page, data (split only),
//           bin (split only: the data file's name at the destination), passphrase (optional)}
//  a page  {kind: "page", manifest (base64 of the manifest's exact bytes, PageBundle.h), title,
//           inputs: [{path, bytes, sha256}] (one per manifest item, in order), encrypt (bool),
//           bundle, page, passphrase (optional, encrypted pages only)}
// `page`, `data` and `bundle` are empty files the resident created (O_EXCL, mode 0600) in private
// folders and keeps; the helper only opens them, checks each is an empty private regular file of
// this user, and writes it. It creates and deletes nothing. A page's items are read once, hashed as they are
// read and refused with page_item_changed (details.index, 0-based) when one is missing or its
// size or SHA-256 differs; a bundle over 64 MiB is refused with page_too_large.
// One JSON reply on standard output: {ok, key (the link fragment, "v1.…"; none for a plain page),
//  page: {bytes, sha256}, data: {bytes, sha256}, bundle: {bytes, sha256}} or {ok: false, error}.
// The key and the passphrase travel only over the two pipes.
namespace putgd::encrypt {
bool isEncryptJob(int argc,char** argv);
int runEncryptJob();
}
