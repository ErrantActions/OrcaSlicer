# Native Errant3D

The Errant3D desktop application is an independent ErrantActions product based
on OrcaSlicer. Its primary Home login uses Errant3D's own account-link flow.
Its print host and automatic filament-sync service are opt-in. It does not
reuse an official token namespace or require a Bambu networking plugin.
The account dialog is available from Home and Help without an official account.
Optional Bambu Cloud authentication remains separate for Bambu printers.

## Desktop identity and compatibility

The product display name, setup wizard, About dialog, window icons and Windows
launcher use Errant3D. Windows packaging uses ErrantActions as vendor and an
independent Errant3D install directory, uninstall registry key and shortcuts;
it does not upgrade or uninstall an OrcaSlicer installation.

New default profiles live under `Errant3D` in the platform application-data
location (`%APPDATA%\Errant3D`, `~/Library/Application Support/Errant3D`, or the
XDG config directory). Existing Orca profiles are not copied, moved or deleted.
Explicit `--datadir` and portable `data_dir` remain supported. The currently
isolated `Errant3D-Orca` directory is an explicit override, not the default.

`SLIC3R_APP_KEY` stays `OrcaSlicer`: gettext catalogs, the `OrcaSlicer.conf`
filename and 3MF Application metadata retain their compatibility identity.
Windows still loads `OrcaSlicer.dll`; Linux keeps the `orca-slicer` command and
macOS keeps the internal `OrcaSlicer` executable and bundle layout. macOS bundle
and Linux desktop registration identities are independent Errant3D identities,
while existing `orcaslicer`/`orcasliceropen` deep-link schemes remain supported.
G-code output names Errant3D; preview/config loading also recognizes legacy Orca
and Bambu headers. Preset identifiers, schemas and official-cloud endpoints and
token namespaces are not product-display branding.

The original geometric E3 monogram is defined in
`scripts/generate_errant3d_branding.ps1`, which produces SVG, PNG, multi-size ICO
and PNG-backed ICNS assets without external image services. Upstream artwork is
retained separately. About and License Info credit OrcaSlicer and its upstream
projects; all upstream copyright notices, library credits and `LICENSE.txt`
remain intact.

## Account and transport

Home login and logout act on the Errant3D credential-store entry. Only the
linked account ID and display metadata reach the local Home page; upstream
Orca Cloud identity events cannot replace that display. The default origin is
`https://print.errantactions.com`, editable in the account dialog.
The cloud navigation button opens the Errant3D dashboard in the system browser,
using the browser's own web session rather than exporting desktop tokens.

Account linking uses an explicitly approved browser device link and
cryptographically generated PKCE S256 proof. The browser receives the server's
verification URL, never a desktop access or refresh token. Tokens are stored
only in `wxSecretStore`, under a service containing `Errant3D`, the canonical
server origin and account ID. An unavailable credential store prevents linking;
there is no file fallback.

Origins cannot contain credentials, application paths, queries or fragments.
HTTPS verifies the server certificate. HTTP is accepted only for an explicitly
enabled localhost development origin. Account requests disable redirects, curl
tracing and inherited global HTTP headers. Refresh tokens rotate in the same
isolated credential-store entry before the replacement credentials are used.

## Managed filament synchronization

Automatic synchronization polls every five seconds; native save events journal
local changes immediately and schedule the next poll. Sync now also supports a
manual cycle without enabling automatic polling. Only saved user filament
presets qualify: factory, bundle, external, project-embedded, process and printer
presets do not.
The desktop File > Sync Presets command uses this Errant3D cycle, not upstream
Orca Cloud. Stealth mode suspends Errant3D polling and native application of
incoming changes.

The application-data `errant3d` directory holds noncredential journals keyed by
a SHA-256 namespace of origin and account. A separate ownership index prevents
another account's saved presets from being silently adopted. Each logical edit
gets a persistent UUID and immutable request payload before transmission.
Unacknowledged operations keep their UUID and payload through retries, restart
and relinking. A replay acknowledgement removes that operation, not a newer
local edit; the returned current head is queued for native application.

Incoming immutable snapshots and their change-feed cursor are atomically saved
together before managed preset mutation. Snapshot JSON is staged outside the
managed library and imported through `PresetBundle::import_json_presets`.
Subsequent persistence and deletion use the native preset collection. No
filesystem watcher or direct managed-preset JSON writer is involved. Missing
collection entries are eligible for restoration, never inferred deletion.
Explicit deletion events distinguish user actions from account reload and
cloud cleanup; the existing plugin lifecycle dispatcher remains independent.

The journal retains the remote raw JSON and the post-import native JSON
baseline. A later native save overlays only changed or deleted top-level native
members onto the raw shadow. Opaque JSON member slices, including unknown
arrays and large integer lexemes, are copied without reserialization.
Cumulative saved changes can be overlaid onto a newer queued remote head while
the editor is dirty. This avoids inventing defaults for unknown settings.

Incoming updates wait durably while any active preset collection has unsaved
edits. Custom parents are imported first; missing parents, inheritance cycles
and unsafe name collisions remain pending with a visible status. Remote
renames retain their old managed name until dependent presets can safely use
the replacement. Sync completion is acknowledged only after the push/pull
cycle and successful incoming application.

Choosing Errant3D filament sync blocks official-cloud filament uploads. That
privacy guard survives unlinking; unlinking never automatically publishes the
private library. Other official-cloud functions and existing Moonraker/K2
printing paths retain their defaults.

## Orca Cloud parity status

The Errant3D account flow is not a compatible implementation of Orca Cloud's
server protocol. Private preset synchronization and community subscriptions
use independent Errant3D APIs under the same linked account. Older device grants
must be explicitly relinked to approve the `cloud` scope; refresh does not add it.

## Native community subscriptions

The native Plugins dialog fetches subscribed and owned community listings from
`/api/community`, using the Errant3D client rather than Orca Cloud credentials.
Plugin discovery, package validation, explicit activation, permission prompts,
updates, changelogs and unsubscribe actions reuse the existing native machinery.
Resource textures install only from generated, reviewed wheel packages; source
texture files are never treated as executable plugins.

Plugin packages and runtime data are isolated under an origin/account SHA-256
namespace. Relinking clears the previous account's in-memory catalog and unloads
its plugins without deleting their packages or changing saved activation intent.
Local plugins are preserved. Downloads hold the account lease through local
installation and its cloud receipt. Only UUID-addressed same-origin file APIs
are accepted, with redirects and global headers disabled, a 100 MiB limit and
300-second timeout. SHA-256, byte size, platform, published/reviewed release,
requested version and minimum slicer compatibility are checked before install.
Compatibility uses the derived engine version, not the legacy four-part Bambu
preset-schema version.
Failed installation receipts remain in an independent account-scoped journal
and retry only while the matching package is still installed. Unsubscribe
cancels pending receipts before contacting the server.

Subscribed bundles use native subscribed-preset origins and canonical bundle
folders, never user-owned preset imports or automatic private-profile uploads.
Account ownership markers persist in application configuration and prevent
another account silently overwriting an installed bundle. Bundle application
waits for clean editors, and installation receipts follow successful native
imports. Subscription refresh does not delete cached bundle files. Explicit
bundle removal retains the existing dialog's confirmation behavior.

The catalog hub and item links open `/?community=hub&kind=plugin` and
`/?community=<uuid>` in the system browser, using its separate web session.
No desktop credentials are exported to HTML. An authenticated embedded Errant3D
catalog would need a separate safe web-session design.

## Discovery and job review

The Errant3D print host uses the multiple-printer selector and desktop printer
discovery/status API. File transfer uses multipart `Http::form_add_file`.
Queued hosts retain their original server/account identity. A credential-state
lease checks that identity and prevents account changes throughout file transfer
and job creation; relinking to another account cannot redirect a queued file.
Creating a job only creates a `queued` job; it never starts a printer.
The upload action opens `/#job=<uuid>` in the normal browser for camera and
bed-clear review, and the upload queue says it is awaiting browser confirmation.
Desktop bearer credentials are not injected into a webview, URL or browser
storage. The dashboard uses its ordinary browser login. There is no arbitrary
G-code control proxy.

Focused Catch2 coverage is in `tests/slic3rutils/test_errant3d.cpp`; filter with
`[Errant3D]`. It covers opaque raw overlays, queued-head deltas, cursor-page raw
slicing, persistent retry identities, deletion queues, account/origin isolation,
origin validation, PKCE, pinned community download paths, platform/package
selection, SHA-256 verification and independent native/plugin lifecycle observation.
Native managed-import regressions in `test_errant3d_presets.cpp` cover refreshing
the clean active editor, retaining unsaved edits and rejecting mixed
filament/printer/process identities before the framework importer runs.
