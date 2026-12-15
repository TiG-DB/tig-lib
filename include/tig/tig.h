#ifndef TIG_TIG_H
#define TIG_TIG_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#if defined(_WIN32) && defined(TIG_SHARED)
#  if defined(TIG_BUILDING_LIBRARY)
#    define TIG_API __declspec(dllexport)
#  else
#    define TIG_API __declspec(dllimport)
#  endif
#else
#  define TIG_API
#endif

typedef enum tig_status {
  TIG_OK = 0,
  TIG_ERROR_INVALID_ARGUMENT = -1,
  TIG_ERROR_GIT = -2,
  TIG_ERROR_BUFFER_TOO_SMALL = -3,
  TIG_ERROR_NOT_FOUND = -4,
  TIG_ERROR_REJECTED = -5,
  /* a remote refused the credentials, or none were given when it asked */
  TIG_ERROR_AUTH = -6,
  /* a remote couldn't be reached: the network, the server, TLS or a proxy */
  TIG_ERROR_NETWORK = -7,
  /* something of that name is already there, and is never replaced */
  TIG_ERROR_EXISTS = -8
} tig_status;

/* milliseconds since the UNIX epoch */
typedef int64_t (*tig_clock_source)(void* context);

typedef struct tig_options {
  const char* repository_storage_base_path;
  /* optional: replaces the system clock, e.g. in tests */
  tig_clock_source clock;
  void* clock_context;
  /* optional: opens repositories that another user owns, e.g. a service's, opened by an administrator. Git refuses
     them by default because their configuration is then someone else's, so set this only when the caller has checked
     who can write to every repository it opens. */
  int allow_other_owners;
} tig_options;

typedef struct tig_repository tig_repository;

/* Writes an armored SSH signature ("-----BEGIN SSH SIGNATURE-----" ...) over content, made with the
   signing key in the "git" namespace, e.g. by `ssh-keygen -Y sign -n git`. signature is NUL-terminated. */
typedef tig_status (*tig_sign_callback)(void* context, const char* content, size_t content_length,
                                        char* signature, size_t signature_size);

typedef struct tig_device {
  /* the key's line in .tig/allowed_signers, e.g. SHA256:<fingerprint> namespaces="git" ssh-ed25519 AAAA... */
  const char* allowed_signer;
  tig_sign_callback sign;
  void* sign_context;
} tig_device;

typedef enum tig_value_type {
  TIG_VALUE_INTEGER,
  TIG_VALUE_DECIMAL,
  TIG_VALUE_TEXT
} tig_value_type;

typedef enum tig_chunk_period {
  TIG_CHUNK_HOUR,
  TIG_CHUNK_DAY,
  TIG_CHUNK_MONTH,
  TIG_CHUNK_YEAR
} tig_chunk_period;

typedef struct tig_column {
  const char* name;
  tig_value_type type;
} tig_column;

typedef struct tig_stream_definition {
  const char* description; /* optional */
  const char* unit;        /* optional */
  const tig_column* columns;
  size_t column_count;
  tig_chunk_period chunk;
  int64_t max_lag_ms;
} tig_stream_definition;

TIG_API const char* tig_version(void);
TIG_API void        tig_git_engine_version(int* major, int* minor, int* revision);
TIG_API const char* tig_get_last_error(void);

TIG_API tig_status  tig_init(const tig_options* options);
TIG_API void        tig_shutdown(void);

TIG_API tig_status  tig_repository_clone(const char* url, const char** path);

/* With a device, the first commit adds .tig/allowed_signers and every commit is signed. The branch is main, which
   TiG hosts take. */
TIG_API tig_status  tig_repository_create(const char* path, const tig_device* device, tig_repository** out);
TIG_API tig_status  tig_repository_open(const char* path, tig_repository** out);
TIG_API void        tig_repository_close(tig_repository* repository);

/* Signs every later commit with the signing key. The key must be listed in .tig/allowed_signers;
   a repository without that file (unsigned legacy history) gains it in a signed commit. */
TIG_API tig_status  tig_repository_set_device(tig_repository* repository, const tig_device* device);

/* commits pending changes to /telemetry, /events, /state and /evidence; succeeds without committing when there are
   none. Rejected in a repository with .tig/allowed_signers until a device is set. */
TIG_API tig_status  tig_repository_commit(tig_repository* repository, const char* message);

/* The name and email that later commits from this repository object carry, as author and committer. Without it, Git's
   configuration decides (user.name and user.email), falling back to "TiG <tig@localhost>". A device's history needn't
   say who owns it, so a client that records on someone's behalf should set this. Neither may contain '<', '>' or a
   line break. */
TIG_API tig_status  tig_repository_set_author(tig_repository* repository, const char* name, const char* email);

/* room for a full hexadecimal commit hash: 64 characters in a SHA-256 repository, and a NUL */
#define TIG_OBJECT_ID_MAX 65

/* The full hexadecimal hash of the current branch's latest commit, e.g. for a notary's signing request.
   TIG_ERROR_NOT_FOUND if the branch has no commits yet. */
TIG_API tig_status  tig_repository_head(tig_repository* repository, char* out, size_t out_size);

/* Renames the current branch to name, e.g. "main" for a repository made before tig_repository_create chose it, which
   a TiG host requires. Nothing is rewritten: the commits stay as they are. Succeeds without change if the branch
   already has that name. TIG_ERROR_EXISTS if another branch has it. A branch already pushed somewhere keeps its old
   name there, so do this before the first push. */
TIG_API tig_status  tig_repository_set_branch(tig_repository* repository, const char* name);

/* --- remotes ---

   Sync with a Git remote, fast-forward only, as a TiG host requires (ROADMAP.md, "TiG host"). Nothing here merges,
   forces or rewrites history: a remote that has moved on is the caller's to deal with. */

/* Fills username and password (e.g. an access token) for url. Returns TIG_OK, or TIG_ERROR_NOT_FOUND if there are
   none. Called at most once for each tig_fetch or tig_push; the library wipes its copies after use. */
typedef tig_status (*tig_credential_callback)(void* context, const char* url, char* username, size_t username_size,
                                              char* password, size_t password_size);

typedef struct tig_remote_options {
  /* https://..., or a path or file:// URL to a repository on disk */
  const char* url;
  /* What this repository calls the remote, e.g. "origin" or "host": 1 to 64 letters, digits and '-'. tig_fetch needs
     it, to keep each remote's copy apart; tig_push ignores it. */
  const char* name;
  /* optional, for a remote that asks for them */
  tig_credential_callback credentials;
  void* credentials_context;
  /* optional, e.g. "pcdb-service/0.4.0" */
  const char* user_agent;
} tig_remote_options;

/* Pushes the current branch to the branch of the same name on the remote, then every signature tag
   (refs/tags/tig/sig/...) that the remote lacks. Succeeds without pushing when the remote is up to date, and when the
   repository has no commits.
   TIG_ERROR_REJECTED, pushing nothing, if the remote's branch has commits this repository doesn't, or isn't an
   ancestor of this one, or if the remote has a signature tag of the same name as one here that isn't the same tag.
   TIG_ERROR_AUTH and TIG_ERROR_NETWORK as described above. */
TIG_API tig_status  tig_push(tig_repository* repository, const tig_remote_options* options);

/* Fetches the remote's copy of the current branch and its signature tags, without changing this repository's own
   branches or tags. They are kept as refs/tig/remote/<name>/heads/<branch> and
   refs/tig/remote/<name>/tags/tig/sig/..., replaced at each fetch, so remotes with different names never mix. A
   remote without the branch fetches only the tags. TIG_ERROR_INVALID_ARGUMENT without a valid name. */
TIG_API tig_status  tig_fetch(tig_repository* repository, const tig_remote_options* options);

/* --- signing keys (COMMITS.md, "Signing keys") ---

   An Ed25519 key that the library holds and signs with, in place of a sign callback of the caller's own. It is kept
   as an unencrypted OpenSSH private key file, which ssh-keygen reads too: protecting that text where it is stored is
   the caller's job, as is wiping any copy of it. */

typedef struct tig_key tig_key;

/* room for the text from tig_key_export */
#define TIG_KEY_EXPORT_MAX 1024
/* room for a signature from tig_key_sign in a namespace of up to 64 characters */
#define TIG_KEY_SIGNATURE_MAX 1024

TIG_API tig_status  tig_key_generate(tig_key** out);
/* reads an OpenSSH private key file; TIG_ERROR_REJECTED if it has a passphrase or isn't Ed25519 */
TIG_API tig_status  tig_key_parse(const char* text, size_t length, tig_key** out);
/* writes the private key as a NUL-terminated OpenSSH private key file */
TIG_API tig_status  tig_key_export(const tig_key* key, char* out, size_t out_size);
/* "ssh-ed25519 AAAA...", with no comment */
TIG_API const char* tig_key_public(const tig_key* key);
/* SHA256:..., as printed by `ssh-keygen -l` */
TIG_API const char* tig_key_fingerprint(const tig_key* key);
/* for tig_repository_create and tig_repository_set_device. It belongs to the key, which must outlive every
   repository using it. */
TIG_API const tig_device* tig_key_device(const tig_key* key);
/* an armored SSH signature over content in the namespace, e.g. "git" or "tig-notary", as
   `ssh-keygen -Y sign` makes */
TIG_API tig_status  tig_key_sign(const tig_key* key, const char* name_space, const void* content,
                                 size_t content_length, char* signature, size_t signature_size);
/* wipes the key from memory */
TIG_API void        tig_key_free(tig_key* key);

/* Checks an armored SSH signature over content, as `ssh-keygen -Y verify` does: it must be an Ed25519 signature in
   name_space, by a key that allowed_signers (in the allowed signers format) lists for principal, and that line's
   namespaces, valid-after and valid-before options must allow it at unix_seconds. principal NULL accepts any
   principal. valid-after and valid-before are read as UTC, where ssh-keygen uses local time unless they end in Z.
   Lines with cert-authority, and principals with wildcards, are skipped.
   TIG_OK if it verifies, TIG_ERROR_REJECTED if not, TIG_ERROR_INVALID_ARGUMENT if the signature can't be read. */
TIG_API tig_status  tig_key_verify(const char* allowed_signers, size_t allowed_signers_length, const char* principal,
                                   const char* name_space, int64_t unix_seconds, const void* content,
                                   size_t content_length, const char* signature, size_t signature_length);

/* --- notary signatures (COMMITS.md, "Signing Convention v1") --- */

/* room for a tag name such as tig/sig/20261020T140000Z */
#define TIG_SIGNATURE_TAG_NAME_MAX 32

/* Checks a tag object a notary returned, as COMMITS.md, "Response", says: a tag of commit object (full hexadecimal),
   named tig/sig/ and its tagger time, with TiG-Signature 1, this Issuer and this Device (the requesting key's
   fingerprint), signed by a key that issuer_keys (the issuer's tig-public-key file) lists for the issuer, at the tagger
   time. Returns the tagger time in *unix_seconds if it isn't NULL.
   TIG_OK, or TIG_ERROR_REJECTED saying which check failed. */
TIG_API tig_status  tig_signature_tag_check(const char* tag, size_t tag_length, const char* object,
                                            const char* issuer, const char* device, const char* issuer_keys,
                                            size_t issuer_keys_length, int64_t* unix_seconds);

/* Stores a signature tag object exactly as given, as refs/tags/<its name>, after checking that it is one: a tag of a
   commit in this repository, named tig/sig/... Check it with tig_signature_tag_check first. name, if not NULL,
   receives its name and needs room for TIG_SIGNATURE_TAG_NAME_MAX bytes.
   TIG_ERROR_EXISTS if a tag of that name is already there, which is never replaced: ask the notary again a second
   later. */
TIG_API tig_status  tig_signature_tag_store(tig_repository* repository, const char* tag, size_t tag_length,
                                            char* name, size_t name_size);

/* never goes backwards for a given repository */
TIG_API tig_status  tig_clock_now(tig_repository* repository, int64_t* unix_ms);

/* succeeds if the stream is already defined identically */
TIG_API tig_status  tig_telemetry_stream_define(tig_repository* repository, const char* stream,
                                                const tig_stream_definition* definition);
/* values are in column order; NULL or "" means no value */
TIG_API tig_status  tig_telemetry_append(tig_repository* repository, const char* stream, int64_t unix_ms,
                                         const char* const* values, size_t value_count);

/* --- YAML values, for events and state --- */

typedef enum tig_node_type {
  TIG_NODE_SCALAR,
  TIG_NODE_LIST,
  TIG_NODE_MAP
} tig_node_type;

typedef struct tig_node tig_node;

/* Each returns NULL when out of memory. A string is always read back as a string (it is quoted where needed);
   tig_node_number takes a YAML integer or decimal, e.g. "57.5", and returns NULL for anything else. */
TIG_API tig_node*      tig_node_string(const char* text);
TIG_API tig_node*      tig_node_integer(int64_t value);
TIG_API tig_node*      tig_node_number(const char* text);
TIG_API tig_node*      tig_node_boolean(int value);
TIG_API tig_node*      tig_node_list(void);
TIG_API tig_node*      tig_node_map(void);
TIG_API tig_node*      tig_node_copy(const tig_node* node);
TIG_API void           tig_node_free(tig_node* node);

/* These take ownership of value, even when they fail, so a constructor can be passed straight in.
   tig_node_set replaces the value of an existing key, keeping its place; maps keep their keys in order. */
TIG_API tig_status     tig_node_append(tig_node* list, tig_node* value);
TIG_API tig_status     tig_node_set(tig_node* map, const char* key, tig_node* value);
/* returns 1 if the key was there */
TIG_API int            tig_node_unset(tig_node* map, const char* key);

TIG_API tig_node_type  tig_node_type_of(const tig_node* node);
/* a scalar's text, or NULL for a list or map */
TIG_API const char*    tig_node_text(const tig_node* node);
/* 0 for a scalar that YAML reads as a number, boolean or null */
TIG_API int            tig_node_is_string(const tig_node* node);
/* items in a list, or keys in a map */
TIG_API size_t         tig_node_count(const tig_node* node);
/* a list's item or a map's value; like strchr, these return a node that is as writable as the one given */
TIG_API tig_node*      tig_node_at(const tig_node* node, size_t index);
TIG_API const char*    tig_node_key_at(const tig_node* node, size_t index);
TIG_API tig_node*      tig_node_get(const tig_node* map, const char* key);
/* maps are equal whatever the order of their keys; a string never equals a number */
TIG_API int            tig_node_equal(const tig_node* left, const tig_node* right);

/* one YAML document; anchors and aliases, and tags other than !!str, are rejected */
TIG_API tig_status     tig_node_parse(const char* yaml, size_t length, tig_node** out);
/* NUL-terminated YAML, in the style of the TiG docs; free it with tig_free */
TIG_API tig_status     tig_node_render(const tig_node* node, char** out);
TIG_API void           tig_free(void* memory);

/* --- state and events (EVENTS.md) ---

   These work on the working tree, like telemetry, and tig_repository_commit commits them. Every write is
   rejected (TIG_ERROR_REJECTED) unless it passes the checks in EVENTS.md, "Writing", and replay of every event
   still succeeds; commits check the same again. */

#define TIG_EVENT_ID_MAX 16
#define TIG_TIME_LATEST INT64_MAX

/* writes state/initial.yaml: a map with kind, and optionally vocabulary and items */
TIG_API tig_status  tig_state_write_initial(tig_repository* repository, const tig_node* initial);
/* state/initial.yaml with the events whose time starts no later than unix_ms applied (TIG_TIME_LATEST for
   all), shaped like initial.yaml and always with items */
TIG_API tig_status  tig_state_replay(tig_repository* repository, int64_t unix_ms, tig_node** state);

/* writes a new event at events/YYYY/<time>.<id>.yaml, choosing an ID that has never been used;
   id needs room for TIG_EVENT_ID_MAX + 1 bytes */
TIG_API tig_status  tig_event_add(tig_repository* repository, const tig_node* event, char* id, size_t id_size);
/* replaces an event, which keeps its ID and moves if its time changes; TIG_ERROR_NOT_FOUND if there is none */
TIG_API tig_status  tig_event_correct(tig_repository* repository, const char* id, const tig_node* event);
TIG_API tig_status  tig_event_delete(tig_repository* repository, const char* id);
TIG_API tig_status  tig_event_read(tig_repository* repository, const char* id, tig_node** event);

/* return anything but TIG_OK to stop; tig_events_each then returns it */
typedef tig_status (*tig_event_visitor)(void* context, const char* id, const tig_node* event);
/* every event, in replay order */
TIG_API tig_status  tig_events_each(tig_repository* repository, tig_event_visitor visit, void* context);

/* --- evidence (EVIDENCE.md) ---

   Evidence is the files that support events: photos, receipts, certificates. Add one with tig_evidence_add, list its
   path in an event's `evidence`, and tig_repository_commit commits both, in one commit or two. Evidence is never
   changed or removed once committed, so a later commit that does either is rejected (TIG_ERROR_REJECTED). */

#define TIG_EVIDENCE_NAME_MAX 100
/* room for a path from tig_evidence_add, "/evidence/" and a name */
#define TIG_EVIDENCE_PATH_MAX (10 + TIG_EVIDENCE_NAME_MAX + 1)

/* Copies the file at source into /evidence as name and stages it, so that events can list it straight away. name is
   1 to TIG_EVIDENCE_NAME_MAX letters, digits, '.', '_' and '-', starting with a letter or digit; NULL uses the source's
   own file name. path receives what an event lists, e.g. /evidence/2024-03-11-invoice.pdf, and needs room for
   TIG_EVIDENCE_PATH_MAX bytes.
   TIG_ERROR_REJECTED if the name isn't allowed, a file of that name is already there (evidence is never replaced) or
   the source is empty; TIG_ERROR_NOT_FOUND if the source can't be found. The file is not committed until
   tig_repository_commit. */
TIG_API tig_status  tig_evidence_add(tig_repository* repository, const char* source, const char* name,
                                     char* path, size_t path_size);

#ifdef __cplusplus
}
#endif

#endif
