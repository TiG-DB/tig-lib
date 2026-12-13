/* Pushes and fetches against bare repositories on disk, with notary signature tags, and checks what arrived with git.
   Needs git on PATH; run from a working directory without tig-sync-work. */
#include "tig/tig.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define WORK "tig-sync-work"
#define LOCAL WORK "/local"
#define REMOTE WORK "/remote.git"
#define CLASHING WORK "/clashing.git"
#define OTHER WORK "/other"
/* a git that doesn't read the user's configuration, with an identity for commits and tags of its own */
#define GIT "git -c user.name=test -c user.email=test@example.com "

/* 2026-10-20T14:00:00Z */
#define SIGNED_AT INT64_C(1792504800)
#define TAG_NAME "tig/sig/20261020T140000Z"

#define CHECK(condition)                                                                          \
  do {                                                                                            \
    if (!(condition)) {                                                                           \
      fprintf(stderr, "%s:%d: CHECK(%s) failed; last error: %s\n", __FILE__, __LINE__, #condition, \
              tig_get_last_error());                                                              \
      ++failures;                                                                                 \
    }                                                                                             \
  } while (0)

static int failures;

static int run(const char* command) {
  int status = system(command);

  if (status != 0) {
    fprintf(stderr, "command failed (%d): %s\n", status, command);
  }
  return status;
}

/* the first line a git command prints, or "" if it fails */
static const char* output(const char* command, char* line, size_t size) {
  char full[1024];
  FILE* file;

  line[0] = '\0';
  snprintf(full, sizeof(full), "%s > " WORK "/output", command);
  if (system(full) != 0 || (file = fopen(WORK "/output", "rb")) == 0) {
    return line;
  }
  if (fgets(line, (int)size, file) == 0) {
    line[0] = '\0';
  }
  fclose(file);
  line[strcspn(line, "\r\n")] = '\0';
  return line;
}

static tig_status record(tig_repository* repository, int64_t unix_ms) {
  static const tig_column columns[] = {{"value", TIG_VALUE_INTEGER}};
  tig_stream_definition definition = {0};
  const char* value = "1";
  tig_status result;

  definition.columns = columns;
  definition.column_count = 1;
  definition.chunk = TIG_CHUNK_DAY;
  definition.max_lag_ms = 60000;
  result = tig_telemetry_stream_define(repository, "test.count", &definition);
  if (result == TIG_OK) {
    result = tig_telemetry_append(repository, "test.count", unix_ms, &value, 1);
  }
  return result == TIG_OK ? tig_repository_commit(repository, 0) : result;
}

static int64_t now_ms = SIGNED_AT * 1000;

static int64_t test_clock(void* context) {
  (void)context;
  return now_ms;
}

/* a tag object as a notary would return it, signed with notary */
static void make_tag(const tig_key* notary, const char* object, const char* name, int64_t tagger_seconds,
                     const char* issuer, const char* device, char* tag, size_t size) {
  char signature[TIG_KEY_SIGNATURE_MAX];
  int length = snprintf(tag, size,
                        "object %s\ntype commit\ntag %s\ntagger TiG Notary <notary@example.com> %lld +0000\n\n"
                        "TiG-Signature: 1\nIssuer: %s\nDevice: %s\n",
                        object, name, (long long)tagger_seconds, issuer, device);

  if (tig_key_sign(notary, "git", tag, (size_t)length, signature, sizeof(signature)) != TIG_OK) {
    tag[0] = '\0';
    return;
  }
  snprintf(tag + length, size - (size_t)length, "%s", signature);
}

static tig_status check_tag(const char* tag, const char* object, const char* device, const char* keys) {
  return tig_signature_tag_check(tag, strlen(tag), object, "example.com", device, keys, strlen(keys), 0);
}

static void signature_tests(tig_repository* repository, const tig_key* key, const char* head) {
  tig_key* notary = 0;
  tig_key* stranger = 0;
  char keys[512];
  char stranger_keys[512];
  char expired_keys[512];
  char tag[2048];
  char tampered[2048];
  char name[TIG_SIGNATURE_TAG_NAME_MAX];
  char* at;
  int64_t when = 0;
  const char* device = tig_key_fingerprint(key);

  CHECK(tig_key_generate(&notary) == TIG_OK);
  CHECK(tig_key_generate(&stranger) == TIG_OK);
  snprintf(keys, sizeof(keys), "example.com namespaces=\"git\",valid-after=\"20261001\" %s\n", tig_key_public(notary));
  snprintf(stranger_keys, sizeof(stranger_keys), "example.com namespaces=\"git\" %s\n", tig_key_public(stranger));
  snprintf(expired_keys, sizeof(expired_keys), "example.com namespaces=\"git\",valid-before=\"20261019\" %s\n",
           tig_key_public(notary));

  make_tag(notary, head, TAG_NAME, SIGNED_AT, "example.com", device, tag, sizeof(tag));
  CHECK(tig_signature_tag_check(tag, strlen(tag), head, "example.com", device, keys, strlen(keys), &when) == TIG_OK);
  CHECK(when == SIGNED_AT);

  /* each check in COMMITS.md, "Response" */
  CHECK(check_tag(tag, "0000000000000000000000000000000000000000", device, keys) == TIG_ERROR_REJECTED);
  CHECK(check_tag(tag, head, "SHA256:someone-else", keys) == TIG_ERROR_REJECTED);
  CHECK(tig_signature_tag_check(tag, strlen(tag), head, "example.org", device, keys, strlen(keys), 0) ==
        TIG_ERROR_REJECTED);
  CHECK(check_tag(tag, head, device, stranger_keys) == TIG_ERROR_REJECTED);
  CHECK(check_tag(tag, head, device, expired_keys) == TIG_ERROR_REJECTED);
  strcpy(tampered, tag);
  at = strstr(tampered, "TiG Notary");
  if (at != 0) {
    at[4] = 'n';
  }
  CHECK(check_tag(tampered, head, device, keys) == TIG_ERROR_REJECTED);
  make_tag(notary, head, "tig/sig/20261020T140001Z", SIGNED_AT, "example.com", device, tampered, sizeof(tampered));
  CHECK(check_tag(tampered, head, device, keys) == TIG_ERROR_REJECTED);
  make_tag(notary, head, "release-1", SIGNED_AT, "example.com", device, tampered, sizeof(tampered));
  CHECK(check_tag(tampered, head, device, keys) == TIG_ERROR_REJECTED);
  make_tag(stranger, head, TAG_NAME, SIGNED_AT, "example.com", device, tampered, sizeof(tampered));
  CHECK(check_tag(tampered, head, device, keys) == TIG_ERROR_REJECTED);
  make_tag(notary, head, TAG_NAME, SIGNED_AT, "example.org", device, tampered, sizeof(tampered));
  CHECK(check_tag(tampered, head, device, keys) == TIG_ERROR_REJECTED);

  /* stored as it is, once */
  CHECK(tig_signature_tag_store(repository, tag, strlen(tag), name, sizeof(name)) == TIG_OK);
  CHECK(strcmp(name, TAG_NAME) == 0);
  CHECK(tig_signature_tag_store(repository, tag, strlen(tag), name, sizeof(name)) == TIG_ERROR_EXISTS);
  make_tag(notary, head, "release-1", SIGNED_AT, "example.com", device, tampered, sizeof(tampered));
  CHECK(tig_signature_tag_store(repository, tampered, strlen(tampered), 0, 0) == TIG_ERROR_REJECTED);

  tig_key_free(stranger);
  tig_key_free(notary);
}

/* gives a made-up token, which a real remote refuses */
static tig_status no_credentials(void* context, const char* url, char* username, size_t username_size, char* password,
                                 size_t password_size) {
  (void)context;
  (void)url;
  snprintf(username, username_size, "tig-test");
  snprintf(password, password_size, "not-a-token");
  return TIG_OK;
}

int main(void) {
  tig_options options = {0};
  tig_remote_options remote = {0};
  tig_repository* repository = 0;
  tig_key* key = 0;
  char branch[256];
  char head[128];
  char line[256];
  char command[512];

  options.clock = test_clock;
  CHECK(tig_init(&options) == TIG_OK);
  CHECK(tig_key_generate(&key) == TIG_OK);
  CHECK(tig_repository_create(LOCAL, tig_key_device(key), &repository) == TIG_OK);
  if (repository == 0 || run("git init -q --bare " REMOTE) != 0) {
    return 1;
  }
  output("git -C " LOCAL " symbolic-ref HEAD", branch, sizeof(branch));
  /* new repositories are on main, which TiG hosts take */
  CHECK(strcmp(branch, "refs/heads/main") == 0);
  /* a repository from before then is renamed, keeping its commits; to the same name is no change */
  output("git -C " LOCAL " rev-parse HEAD", head, sizeof(head));
  CHECK(tig_repository_set_branch(repository, "master") == TIG_OK);
  CHECK(strcmp(output("git -C " LOCAL " symbolic-ref HEAD", line, sizeof(line)), "refs/heads/master") == 0);
  CHECK(strcmp(output("git -C " LOCAL " rev-parse HEAD", line, sizeof(line)), head) == 0);
  CHECK(tig_repository_set_branch(repository, "main") == TIG_OK);
  CHECK(tig_repository_set_branch(repository, "main") == TIG_OK);
  CHECK(strcmp(output("git -C " LOCAL " symbolic-ref HEAD", line, sizeof(line)), "refs/heads/main") == 0);
  CHECK(strcmp(output("git -C " LOCAL " rev-parse HEAD", line, sizeof(line)), head) == 0);
  CHECK(tig_repository_set_branch(repository, "no..dots") == TIG_ERROR_INVALID_ARGUMENT);
  CHECK(run("git -C " LOCAL " branch other") == 0);
  CHECK(tig_repository_set_branch(repository, "other") == TIG_ERROR_EXISTS);
  CHECK(run("git -C " LOCAL " branch -D other") == 0);

  /* the author is set, not taken from Git's configuration */
  CHECK(tig_repository_set_author(repository, "PC <db>", "pc@example.com") == TIG_ERROR_INVALID_ARGUMENT);
  CHECK(tig_repository_set_author(repository, "PC-db", "pcdb@localhost") == TIG_OK);
  CHECK(record(repository, now_ms) == TIG_OK);
  CHECK(strcmp(output("git -C " LOCAL " log -1 --format=%an/%ae/%cn/%ce", line, sizeof(line)),
               "PC-db/pcdb@localhost/PC-db/pcdb@localhost") == 0);

  /* the first push, then one with nothing to do */
  remote.url = REMOTE;
  remote.user_agent = "tig-sync-test/1";
  CHECK(tig_push(repository, &remote) == TIG_OK);
  output("git -C " LOCAL " rev-parse HEAD", head, sizeof(head));
  /* the hash of the latest commit, which a signing request names */
  CHECK(tig_repository_head(repository, line, sizeof(line)) == TIG_OK && strcmp(line, head) == 0);
  CHECK(tig_repository_head(repository, line, TIG_OBJECT_ID_MAX - 1) == TIG_ERROR_BUFFER_TOO_SMALL);
  snprintf(command, sizeof(command), "git --git-dir=" REMOTE " rev-parse %s", branch);
  CHECK(head[0] != '\0' && strcmp(output(command, line, sizeof(line)), head) == 0);
  CHECK(tig_push(repository, &remote) == TIG_OK);

  /* a fast-forward */
  now_ms += 60000;
  CHECK(record(repository, now_ms) == TIG_OK);
  CHECK(tig_push(repository, &remote) == TIG_OK);
  output("git -C " LOCAL " rev-parse HEAD", head, sizeof(head));
  CHECK(strcmp(output(command, line, sizeof(line)), head) == 0);

  /* signature tags are checked, stored and pushed */
  signature_tests(repository, key, head);
  CHECK(tig_push(repository, &remote) == TIG_OK);
  CHECK(strcmp(output("git --git-dir=" REMOTE " rev-parse refs/tags/" TAG_NAME, line, sizeof(line)),
               output("git -C " LOCAL " rev-parse refs/tags/" TAG_NAME, head, sizeof(head))) == 0);
  CHECK(line[0] != '\0');

  /* a remote with another tag of the same name */
  CHECK(run("git clone -q --bare " REMOTE " " CLASHING) == 0);
  snprintf(command, sizeof(command), GIT "--git-dir=" CLASHING " tag -f -a -m clash " TAG_NAME " %s", branch);
  CHECK(run(command) == 0);
  remote.url = CLASHING;
  CHECK(tig_push(repository, &remote) == TIG_ERROR_REJECTED);

  /* a remote that moved on: rejected before and after fetching what it has */
  snprintf(command, sizeof(command), "git clone -q -b %s " REMOTE " " OTHER, branch + strlen("refs/heads/"));
  CHECK(run(command) == 0);
  CHECK(run(GIT "-C " OTHER " commit -q --allow-empty -m elsewhere") == 0);
  CHECK(run(GIT "-C " OTHER " push -q origin HEAD") == 0);
  remote.url = REMOTE;
  CHECK(tig_push(repository, &remote) == TIG_ERROR_REJECTED);
  /* fetching needs a name that makes one ref component */
  CHECK(tig_fetch(repository, &remote) == TIG_ERROR_INVALID_ARGUMENT);
  remote.name = "a/b";
  CHECK(tig_fetch(repository, &remote) == TIG_ERROR_INVALID_ARGUMENT);
  remote.name = "..";
  CHECK(tig_fetch(repository, &remote) == TIG_ERROR_INVALID_ARGUMENT);
  remote.name = "origin";
  CHECK(tig_fetch(repository, &remote) == TIG_OK);
  snprintf(command, sizeof(command), "git -C " LOCAL " rev-parse refs/tig/remote/origin/heads/%s",
           branch + strlen("refs/heads/"));
  CHECK(strcmp(output(command, line, sizeof(line)), output("git -C " OTHER " rev-parse HEAD", head, sizeof(head))) == 0);
  CHECK(output("git -C " LOCAL " rev-parse refs/tig/remote/origin/tags/" TAG_NAME, line, sizeof(line))[0] != '\0');
  CHECK(tig_push(repository, &remote) == TIG_ERROR_REJECTED);
  /* and our own branch is left alone */
  CHECK(strcmp(output("git -C " LOCAL " rev-parse HEAD", line, sizeof(line)), head) != 0);

  /* a second remote keeps its own copy: its branch hasn't moved, and its tag is the other one */
  remote.url = CLASHING;
  remote.name = "backup";
  CHECK(tig_fetch(repository, &remote) == TIG_OK);
  snprintf(command, sizeof(command), "git -C " LOCAL " rev-parse refs/tig/remote/backup/heads/%s",
           branch + strlen("refs/heads/"));
  CHECK(strcmp(output(command, line, sizeof(line)), output("git -C " LOCAL " rev-parse HEAD", head, sizeof(head))) == 0);
  snprintf(command, sizeof(command), "git -C " LOCAL " rev-parse refs/tig/remote/origin/heads/%s",
           branch + strlen("refs/heads/"));
  CHECK(strcmp(output(command, line, sizeof(line)), output("git -C " OTHER " rev-parse HEAD", head, sizeof(head))) == 0);
  CHECK(strcmp(output("git -C " LOCAL " rev-parse refs/tig/remote/backup/tags/" TAG_NAME, line, sizeof(line)),
               output("git -C " LOCAL " rev-parse refs/tags/" TAG_NAME, head, sizeof(head))) != 0);
  CHECK(strcmp(output("git -C " LOCAL " rev-parse refs/tig/remote/origin/tags/" TAG_NAME, line, sizeof(line)),
               head) == 0);

  /* a remote that isn't there */
  remote.url = WORK "/missing.git";
  CHECK(tig_push(repository, &remote) != TIG_OK);
  remote.url = 0;
  CHECK(tig_push(repository, &remote) == TIG_ERROR_INVALID_ARGUMENT);

  /* Optional, over the network: TIG_TEST_HTTPS_URL names a public repository that can be fetched without signing
     in, and that refuses pushes without credentials, e.g. one on GitHub. */
  remote.url = getenv("TIG_TEST_HTTPS_URL");
  if (remote.url != 0 && remote.url[0] != '\0') {
    remote.name = "https";
    CHECK(tig_fetch(repository, &remote) == TIG_OK);
    CHECK(tig_push(repository, &remote) == TIG_ERROR_AUTH);
    remote.credentials = no_credentials;
    CHECK(tig_push(repository, &remote) == TIG_ERROR_AUTH);
    remote.credentials = 0;
    remote.url = "https://tig-test.invalid/nothing.git";
    CHECK(tig_fetch(repository, &remote) == TIG_ERROR_NETWORK);
  }

  tig_repository_close(repository);
  tig_key_free(key);
  tig_shutdown();
  if (failures == 0) {
    printf("sync test passed\n");
  }
  return failures == 0 ? 0 : 1;
}
