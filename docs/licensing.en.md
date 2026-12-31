<!-- SPDX-License-Identifier: MIT -->
# Licensing and provenance

[中文](licensing.md) · [English](licensing.en.md)

This document explains how XiaoTai accepts contributions, how third-party code
may enter the repository, and how license problems are handled.
Current asset records live in the [third-party list](../THIRD_PARTY.en.md).

This document is not legal advice.

## Project license

Project-owned code and documentation use the [MIT License](../LICENSE).
By submitting a contribution, you license it under MIT (inbound = outbound).
Third-party content keeps its original license and does not become MIT merely
because it is stored here.

New project-owned source and documentation should carry
`SPDX-License-Identifier: MIT`. Existing files are not bulk-updated.

## DCO sign-off

This repository uses Developer Certificate of Origin 1.1 (DCO), not a CLA.
The verbatim text is in the root [`DCO`](../DCO) file and at
[developercertificate.org](https://developercertificate.org/).

Every commit must include a sign-off line whose name and email match the author:

```text
Signed-off-by: Name <email>
```

Use a real, reachable name and email. Sign new commits with:

```bash
git commit -s
```

To add sign-off to existing commits on a branch you may rewrite:

```bash
git rebase --signoff origin/3.0
```

[License checks](../.github/workflows/license-checks.yml) run `dco` and `third-party` on PRs targeting `3.0`, `3.1`, or `2.1`.
PRs targeting the default release branch `main` trigger a [separate check](../.github/workflows/reject-main-pr.yml) for the `release` label instead.

Sign-off and provenance requirements apply to all branches.
Merge commits with two or more parents are not checked.

GitHub-generated merge commits whose author is GitHub and whose subject starts
with `Merge ` are also skipped.
All other commits, including ordinary web-edit commits, still need a matching
`Signed-off-by` line.

## License admission

Allowed without extra approval: MIT, BSD-2-Clause, BSD-3-Clause, Apache-2.0,
ISC, Zlib, BSL-1.0, Unlicense, CC0, and IJG. Fonts may also use OFL-1.1.

IJG (Independent JPEG Group License) is a permissive license; binary
distributions of IJG-licensed components must retain its required acknowledgment
in accompanying documentation ("This software is based in part on the work of
the Independent JPEG Group.").

Maintainer approval is required for each LGPL-2.1, LGPL-3.0, MPL-2.0, or EPL
component, and for CC-BY media and similar assets. The default is to refuse.
Approved material must live in a separate directory, keep its original license,
and record the approval in `THIRD_PARTY.md`.

Do not introduce GPL-2.0, GPL-3.0, AGPL, SSPL, unlicensed material,
non-commercial-only terms, unknown provenance, vendor NDA or leaked code, or
CC-BY-SA / CC-BY-NC code snippets.

## Bringing in third-party code

Place third-party code in a dedicated `third_party/` directory, or in an
existing location such as `product/third_party/`,
`platforms/**/third_party/`, or a component `vendor/` tree.
Do not alter upstream license headers. Keep upstream `LICENSE` and `NOTICE`.

Record the source URL, version or commit, SHA-256, and SPDX license identifier
in `THIRD_PARTY.md`. If you modify third-party code, mark the change in the
file or in the vendor notes. Do not copy code of unclear license from blogs,
forums, or Q&A sites.

The `third-party` CI job requires a `THIRD_PARTY.md` update when a pull request
adds or changes `LICENSE*`, `COPYING*`, or `NOTICE*` files, or content under
`third_party/` or `vendor/`.

New files that declare GPL, AGPL, or SSPL fail the check.
New files that declare LGPL only warn that approval is required.
Existing files are not scanned retroactively.

## Vendor SDKs

Use only publicly redistributable vendor SDK releases.
NDA material, unpublished packages, and privately obtained code must not enter
this repository.

## AI-generated code

The submitter is responsible for the provenance of AI-assisted work.
Do not ask an AI system to reproduce someone else's copyrighted code.
If a result looks copied, document the source or rewrite it so it no longer
matches the original. DCO sign-off still applies.

## Infringement or license issues

Open an issue for infringement, license conflict, or unknown provenance.
If public discussion would spread the problem, use the private channel in
[SECURITY.md](../SECURITY.md). Maintainers will remove or replace the material
after review.
