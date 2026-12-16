#pragma once
// Encrypted links (#2079) in putgd-cli:
//   putgd-cli upload [--encrypt] [--passphrase-file F] [--profile ID] [--socket P] PATH...
//       upload.files for these files; --encrypt encrypts them (with the passphrase in F, one
//       line, when given) whatever the destination's Encrypted links setting says.
//   putgd-cli open URL|- [-o PATH] [--passphrase-file F]   (- reads the link from standard input)
//       downloads an encrypted link or a page (#2179) and opens it here. It first fetches and
//       checks the page (parsePage): the bytes before and after the one data element must equal
//       one of put.gd's pinned viewers (the current one or one released before it) around its
//       marker (the two-file form's CSP has connect-src 'self' in place of 'none'), and the
//       element must be a form that viewer has. Only then, and only for an encrypted form, does it
//       read the key (the link's fragment, which is never sent) and the passphrase. A plain page
//       asked for over plain http (this computer excepted), or redirected from http to another
//       http address, is refused (page_insecure_link); a redirect from https to http is refused
//       by the fetch itself, for every link, as encrypt_download_failed. A page opens into PATH
//       as a new folder: each item as NN-name and page.json with the title, names, types, sizes
//       and captions; a bundle that breaks the format is page_damaged.
//   putgd-cli --encrypt-probe URL|-
//       the resident's Test check: fetches URL (or one line of standard input) as a visitor
//       and reports how it was served.
// Each prints one JSON line.
namespace putgd::cli {
bool isEncryptCommand(int argc,char** argv);
int runEncryptCommand(int argc,char** argv);
}
