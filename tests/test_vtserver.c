/*
 * Unit tests for the vtserver protocol engine.
 *
 * vtserver.c is included directly so that the tests can drive its internal
 * functions and inspect its globals. main() is renamed out of the way.
 */

#include <sys/stat.h>
#include <sys/wait.h>
#include <sys/socket.h>
#include <signal.h>

#define main vtserver_main
#include "../vtserver/vtserver.c"
#undef main

#include "vttest.h"

int vt_tests_run = 0;
int vt_checks_failed = 0;
const char *vt_current_test = NULL;

static char tmpdir[] = "/tmp/vtserver-test-XXXXXX";
static char scratch[256];	/* Path of the file backing portfd */

/* Path of a per-test file inside the scratch directory */
static char *tmppath(const char *name)
{
  static char path[512];
  snprintf(path, sizeof(path), "%s/%s", tmpdir, name);
  return path;
}

/* Reset all of vtserver's global state between tests */
static void reset_state(void)
{
  int i;

  if (recfd >= 0) close(recfd);
  recfd = -1;
  lastrec = -2;
  for (i = 0; i < 256; i++) {
    free(recname[i]);
    recname[i] = NULL;
  }
  memset(&vtcmd, 0, sizeof(vtcmd));
  memset(&vtreply, 0, sizeof(vtreply));
  memset(inbuf, 0, sizeof(inbuf));
  havesentbootcode = 1;
  free(port);
  port = NULL;
}

/* Point portfd at a file preloaded with the given octets, so that the
 * functions under test read them as if they came from the serial line.
 */
static void feed_port(const unsigned char *data, size_t len)
{
  int fd;

  snprintf(scratch, sizeof(scratch), "%s/port", tmpdir);
  fd = open(scratch, O_RDWR | O_CREAT | O_TRUNC, 0600);
  if (fd == -1) { perror("open port file"); exit(2); }
  if (len && write(fd, data, len) != (ssize_t) len)
    { perror("write port file"); exit(2); }
  lseek(fd, 0, SEEK_SET);
  if (portfd > 2) close(portfd);
  portfd = fd;
}

/* Read back everything written to portfd by the code under test */
static size_t drain_port(unsigned char *buf, size_t max)
{
  ssize_t n;

  lseek(portfd, 0, SEEK_SET);
  n = read(portfd, buf, max);
  return (n < 0) ? 0 : (size_t) n;
}

/* Create a record file holding `blocks' blocks; byte b of block n is
 * (unsigned char)(n + b) unless fill is given, in which case it is used.
 */
static char *make_record(const char *name, int blocks, int fill, int use_fill)
{
  char *path = tmppath(name);
  static char kept[512];
  unsigned char block[BLKSIZE];
  int n, i, fd;

  fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0600);
  if (fd == -1) { perror("open record"); exit(2); }
  for (n = 0; n < blocks; n++) {
    for (i = 0; i < BLKSIZE; i++)
      block[i] = use_fill ? (unsigned char) fill : (unsigned char) (n + i);
    if (write(fd, block, BLKSIZE) != BLKSIZE) { perror("write record"); exit(2); }
  }
  close(fd);
  strncpy(kept, path, sizeof(kept) - 1);
  return kept;
}

static void set_record(int rec, const char *path)
{
  free(recname[rec]);
  recname[rec] = strdup(path);
}

/* Build a command message; data may be NULL for the 8-octet form. */
static size_t build_cmd(unsigned char *out, unsigned char cmd,
			unsigned char record, unsigned char blklo,
			unsigned char blkhi, const unsigned char *data,
			int good_checksum)
{
  unsigned char sum0, sum1;
  size_t len = 0;
  int i;

  out[len++] = VT_HDR1; out[len++] = VT_HDR2;
  out[len++] = cmd; out[len++] = record;
  out[len++] = blklo; out[len++] = blkhi;

  sum0 = VT_HDR1 ^ cmd ^ blklo;
  sum1 = VT_HDR2 ^ record ^ blkhi;

  if (data != NULL) {
    for (i = 0; i < BLKSIZE; i++) {
      out[len++] = data[i];
      if ((i % 2) == 0) sum0 ^= data[i]; else sum1 ^= data[i];
    }
  }
  if (!good_checksum) sum0 ^= 0xff;
  out[len++] = sum0; out[len++] = sum1;
  return len;
}

/*
 * get_command()
 */

static void test_get_command_reads_read_cmd(void)
{
  unsigned char msg[8];
  size_t len = build_cmd(msg, VTC_READ, 3, 0x34, 0x12, NULL, 1);

  feed_port(msg, len);
  CHECK_INT(get_command(&vtcmd), 1);
  CHECK_INT(vtcmd.hdr1, VT_HDR1);
  CHECK_INT(vtcmd.hdr2, VT_HDR2);
  CHECK_INT(vtcmd.cmd, VTC_READ);
  CHECK_INT(vtcmd.record, 3);
  CHECK_INT(vtcmd.blklo, 0x34);
  CHECK_INT(vtcmd.blkhi, 0x12);
}

static void test_get_command_rejects_bad_headers(void)
{
  unsigned char bad1[2];
  unsigned char msg[8];
  int saved, devnull;

  /* Unrecognised octets are echoed to fd 1 as console traffic */
  fflush(stdout);
  saved = dup(1);
  devnull = open("/dev/null", O_WRONLY);
  dup2(devnull, 1);

  bad1[0] = 'x';
  feed_port(bad1, 1);
  CHECK_INT(get_command(&vtcmd), 0);

  build_cmd(msg, VTC_READ, 0, 0, 0, NULL, 1);
  msg[1] = 0;			/* Wrong second header octet */
  feed_port(msg, 8);
  CHECK_INT(get_command(&vtcmd), 0);

  dup2(saved, 1); close(saved); close(devnull);
}

static void test_get_command_rejects_bad_checksum(void)
{
  unsigned char msg[8];
  size_t len = build_cmd(msg, VTC_READ, 1, 2, 0, NULL, 0);

  feed_port(msg, len);
  CHECK_INT(get_command(&vtcmd), 0);
}

static void test_get_command_quick_needs_no_checksum(void)
{
  unsigned char msg[6];

  msg[0] = VT_HDR1; msg[1] = VT_HDR2; msg[2] = VTC_QUICK;
  msg[3] = 7; msg[4] = 1; msg[5] = 0;

  feed_port(msg, sizeof(msg));
  CHECK_INT(get_command(&vtcmd), 1);
  CHECK_INT(vtcmd.cmd, VTC_QUICK);
  CHECK_INT(vtcmd.record, 7);
}

static void test_get_command_write_fills_inbuf(void)
{
  unsigned char msg[8 + BLKSIZE];
  unsigned char data[BLKSIZE];
  size_t len;
  int i;

  for (i = 0; i < BLKSIZE; i++) data[i] = (unsigned char) (i * 7 + 1);
  len = build_cmd(msg, VTC_WRITE, 2, 5, 0, data, 1);

  feed_port(msg, len);
  CHECK_INT(get_command(&vtcmd), 1);
  CHECK_INT(vtcmd.cmd, VTC_WRITE);
  CHECK_INT(memcmp(inbuf, data, BLKSIZE), 0);
}

/* Stand in for a PDP-11 sitting in ODT: acknowledge every L/D line with the
 * '@' prompt, and answer the final S (start) line with 'S'. Runs in a child
 * process on the far end of `fd'.
 */
static void odt_responder(int fd)
{
  char line[64], ch, ack;
  size_t n = 0;

  ch = '@';			/* The prompt that makes vtserver start talking */
  if (write(fd, &ch, 1) != 1) return;

  while (read(fd, &ch, 1) == 1) {
    if (ch != '\r' && ch != '\n') {
      if (n < sizeof(line) - 1) line[n++] = ch;
      continue;
    }
    line[n] = '\0';
    ack = (line[0] == 'S') ? 'S' : '@';
    n = 0;
    if (write(fd, &ack, 1) != 1) break;
    if (ack == 'S') break;
  }
  close(fd);
}

static void test_get_command_downloads_bootcode_to_odt(void)
{
  int sv[2], status, saved, devnull;
  pid_t pid;

  if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == -1)
    { perror("socketpair"); exit(2); }

  fflush(stdout);
  pid = fork();
  if (pid == -1) { perror("fork"); exit(2); }
  if (pid == 0) { close(sv[0]); odt_responder(sv[1]); _exit(0); }
  close(sv[1]);

  /* ODT echoes are copied to stdout as they arrive */
  saved = dup(1);
  devnull = open("/dev/null", O_WRONLY);
  dup2(devnull, 1);

  portfd = sv[0];
  havesentbootcode = 0;

  CHECK_INT(get_command(&vtcmd), 0);	/* Bootstrap download, not a command */
  CHECK_INT(havesentbootcode, 1);

  fflush(stdout);
  dup2(saved, 1); close(saved); close(devnull);

  CHECK_INT(waitpid(pid, &status, 0), pid);
  close(sv[0]);
  portfd = -1;
}

/*
 * send_reply()
 */

static void test_send_reply_plain_command(void)
{
  unsigned char out[16];
  size_t n;

  vtcmd.cmd = VTC_OPEN;
  memset(&vtreply, 0, sizeof(vtreply));
  vtreply.hdr1 = VT_HDR1; vtreply.hdr2 = VT_HDR2;
  vtreply.cmd = VTC_OPEN; vtreply.record = 4;
  vtreply.blklo = 9; vtreply.blkhi = 1;

  feed_port(NULL, 0);
  send_reply();
  n = drain_port(out, sizeof(out));

  CHECK_INT(n, 8);
  CHECK_INT(out[0], VT_HDR1);
  CHECK_INT(out[1], VT_HDR2);
  CHECK_INT(out[2], VTC_OPEN);
  CHECK_INT(out[3], 4);
  CHECK_INT(out[4], 9);
  CHECK_INT(out[5], 1);
  CHECK_INT(out[6], VT_HDR1 ^ VTC_OPEN ^ 9);
  CHECK_INT(out[7], VT_HDR2 ^ 4 ^ 1);
}

static void test_send_reply_read_includes_data_in_checksum(void)
{
  unsigned char out[16 + BLKSIZE];
  unsigned char sum0, sum1;
  size_t n;
  int i;

  for (i = 0; i < BLKSIZE; i++) inbuf[i] = (char) (i + 3);

  vtcmd.cmd = VTC_READ;
  memset(&vtreply, 0, sizeof(vtreply));
  vtreply.hdr1 = VT_HDR1; vtreply.hdr2 = VT_HDR2;
  vtreply.cmd = VTC_READ; vtreply.record = 1;
  vtreply.blklo = 2; vtreply.blkhi = 0;

  feed_port(NULL, 0);
  send_reply();
  n = drain_port(out, sizeof(out));

  CHECK_INT(n, 8 + BLKSIZE);
  CHECK_INT(memcmp(out + 6, inbuf, BLKSIZE), 0);

  sum0 = VT_HDR1 ^ VTC_READ ^ 2;
  sum1 = VT_HDR2 ^ 1 ^ 0;
  for (i = 0; i < BLKSIZE; i++) {
    if ((i % 2) == 0) sum0 ^= (unsigned char) inbuf[i];
    else sum1 ^= (unsigned char) inbuf[i];
  }
  CHECK_INT(out[6 + BLKSIZE], sum0);
  CHECK_INT(out[7 + BLKSIZE], sum1);
}

static void test_send_reply_quick_sends_bare_block(void)
{
  unsigned char out[16 + BLKSIZE];
  size_t n;
  int i;

  for (i = 0; i < BLKSIZE; i++) inbuf[i] = (char) (255 - (i & 0xff));

  vtcmd.cmd = VTC_QUICK;
  vtreply.cmd = VTC_QUICK;

  feed_port(NULL, 0);
  send_reply();
  n = drain_port(out, sizeof(out));

  CHECK_INT(n, 1 + BLKSIZE);
  CHECK_INT(out[0], VTC_QUICK);
  CHECK_INT(memcmp(out + 1, inbuf, BLKSIZE), 0);
}

static void test_send_reply_quick_error_sends_one_octet(void)
{
  unsigned char out[16];
  size_t n;

  vtcmd.cmd = VTC_QUICK;
  vtreply.cmd = VTE_EOF << 4;

  feed_port(NULL, 0);
  send_reply();
  n = drain_port(out, sizeof(out));

  CHECK_INT(n, 1);
  CHECK_INT(out[0] >> 4, VTE_EOF);
}

/*
 * do_command()
 */

static void run_command(unsigned char cmd, unsigned char record, int block)
{
  memset(&vtcmd, 0, sizeof(vtcmd));
  vtcmd.hdr1 = VT_HDR1; vtcmd.hdr2 = VT_HDR2;
  vtcmd.cmd = cmd; vtcmd.record = record;
  vtcmd.blklo = (unsigned char) (block & 0xff);
  vtcmd.blkhi = (unsigned char) ((block >> 8) & 0xff);
  do_command();
}

static void test_do_command_read_returns_block(void)
{
  int i;

  set_record(0, make_record("rec0", 3, 0, 0));
  run_command(VTC_READ, 0, 2);

  CHECK_INT(vtreply.cmd, VTC_READ);	/* No error bits set */
  for (i = 0; i < BLKSIZE; i++)
    CHECK_INT((unsigned char) inbuf[i], (unsigned char) (2 + i));
}

static void test_do_command_read_past_end_is_eof(void)
{
  set_record(0, make_record("rec_eof", 1, 0, 0));
  run_command(VTC_READ, 0, 4);

  CHECK_INT(vtreply.cmd >> 4, VTE_EOF);
}

static void test_do_command_unknown_record_errors(void)
{
  run_command(VTC_READ, 42, 0);
  CHECK_INT(vtreply.cmd >> 4, VTE_NOREC);
}

static void test_do_command_unknown_command_errors(void)
{
  set_record(0, make_record("rec_nocmd", 1, 0, 0));
  run_command(99, 0, 0);
  CHECK_INT(vtreply.cmd >> 4, VTE_NOCMD);
}

static void test_do_command_zeroread_detects_zero_block(void)
{
  set_record(1, make_record("rec_zero", 1, 0, 1));
  run_command(VTC_ZEROREAD, 1, 0);
  CHECK_INT(vtreply.cmd, VTC_ZEROREAD);
}

static void test_do_command_zeroread_falls_back_to_read(void)
{
  set_record(1, make_record("rec_nonzero", 1, 0xab, 1));
  run_command(VTC_ZEROREAD, 1, 0);
  CHECK_INT(vtreply.cmd, VTC_READ);
}

static void test_do_command_quick_clears_command(void)
{
  set_record(0, make_record("rec_quick", 1, 0x5a, 1));
  run_command(VTC_QUICK, 0, 0);
  CHECK_INT(vtreply.cmd, VTC_QUICK);
  CHECK_INT((unsigned char) inbuf[0], 0x5a);
}

static void test_do_command_write_persists_block(void)
{
  char *path = make_record("rec_write", 2, 0, 1);
  unsigned char check[BLKSIZE];
  int fd, i;

  set_record(5, path);
  for (i = 0; i < BLKSIZE; i++) inbuf[i] = (char) (i & 0x7f);
  run_command(VTC_WRITE, 5, 1);
  CHECK_INT(vtreply.cmd, VTC_WRITE);

  fd = open(path, O_RDONLY);
  CHECK(fd >= 0);
  lseek(fd, BLKSIZE, SEEK_SET);
  CHECK_INT(read(fd, check, BLKSIZE), BLKSIZE);
  CHECK_INT(memcmp(check, inbuf, BLKSIZE), 0);
  close(fd);
}

static void test_do_command_creates_missing_record_file(void)
{
  char *path = tmppath("rec_new");

  unlink(path);
  set_record(6, path);
  run_command(VTC_WRITE, 6, 0);
  CHECK_INT(vtreply.cmd, VTC_WRITE);
  CHECK_INT(access(path, F_OK), 0);
}

static void test_do_command_open_and_close(void)
{
  set_record(0, make_record("rec_openclose", 1, 0, 0));

  run_command(VTC_OPEN, 0, 0);
  CHECK_INT(vtreply.cmd, VTC_OPEN);
  CHECK_INT(lastrec, 0);

  run_command(VTC_CLOSE, 0, 0);
  CHECK_INT(vtreply.cmd, VTC_CLOSE);
  CHECK_INT(lastrec, -1);
  recfd = -1;			/* do_command closed it already */
}

static void test_do_command_reuses_open_record(void)
{
  int firstfd;

  set_record(0, make_record("rec_reuse", 2, 0, 0));
  run_command(VTC_READ, 0, 0);
  firstfd = recfd;
  run_command(VTC_READ, 0, 1);
  CHECK_INT(recfd, firstfd);
  CHECK_INT(vtreply.cmd, VTC_READ);
}

static void test_do_command_falls_back_to_read_only_open(void)
{
  char *path = make_record("rec_ro", 1, 0x11, 1);

  if (chmod(path, 0444) == -1) { perror("chmod"); exit(2); }
  set_record(0, path);
  run_command(VTC_READ, 0, 0);
  CHECK_INT(vtreply.cmd, VTC_READ);
  CHECK_INT((unsigned char) inbuf[0], 0x11);
  chmod(path, 0644);
}

/* Every 100K of traffic is reported on stderr; drive that boundary */
static void test_do_command_reports_progress_at_100k(void)
{
  set_record(0, make_record("rec_big", 201, 0, 0));

  run_command(VTC_READ, 0, 200);	/* offset == 102400 */
  CHECK_INT(vtreply.cmd, VTC_READ);

  run_command(VTC_WRITE, 0, 200);
  CHECK_INT(vtreply.cmd, VTC_WRITE);
}

/*
 * read_config()
 */

static void write_vtrc(const char *contents)
{
  FILE *f = fopen(tmppath(".vtrc"), "w");

  if (f == NULL) { perror("write .vtrc"); exit(2); }
  fputs(contents, f);
  fclose(f);
}

static void test_read_config_parses_port_and_records(void)
{
  char cwd[512];

  write_vtrc("true\n"
	     "/dev/ttyTEST\n"
	     "# a comment line\n"
	     "recordA\n"
	     "recordB\n");

  if (getcwd(cwd, sizeof(cwd)) == NULL) { perror("getcwd"); exit(2); }
  if (chdir(tmpdir) == -1) { perror("chdir"); exit(2); }
  read_config();
  if (chdir(cwd) == -1) { perror("chdir back"); exit(2); }

  CHECK_STR(port, "/dev/ttyTEST");
  CHECK_STR(recname[0], "recordA");
  CHECK_STR(recname[1], "recordB");
  CHECK(recname[2] == NULL);
}

static void test_read_config_missing_file_exits(void)
{
  pid_t pid;
  int status;

  fflush(stdout);		/* Don't let the child flush our buffer twice */
  pid = fork();

  if (pid == -1) { perror("fork"); exit(2); }
  if (pid == 0) {			/* Child: read_config() calls exit(1) */
    if (chdir("/") == -1) _exit(3);
    freopen("/dev/null", "w", stderr);
    read_config();
    _exit(0);
  }
  CHECK_INT(waitpid(pid, &status, 0), pid);
  CHECK(WIFEXITED(status));
  CHECK_INT(WEXITSTATUS(status), 1);
}

/*
 * setraw()
 */

static void test_setraw_puts_tty_in_raw_mode(void)
{
  int fd = open("/dev/ptmx", O_RDWR);
  struct termios t;

  if (fd == -1) {
    printf("  SKIP no /dev/ptmx available\n");
    return;
  }
  setraw(fd, "ptmx", 1);
  CHECK_INT(tcgetattr(fd, &t), 0);
  CHECK_INT(t.c_lflag & (ICANON | ECHO | ISIG), 0);
  CHECK_INT(t.c_oflag & OPOST, 0);
  CHECK((t.c_cflag & CS8) != 0);
  CHECK_INT(t.c_cc[VMIN], 1);
  CHECK_INT(t.c_cc[VTIME], 0);
  close(fd);
}

static void test_setraw_on_non_tty_exits(void)
{
  pid_t pid;
  int status;

  fflush(stdout);
  pid = fork();

  if (pid == -1) { perror("fork"); exit(2); }
  if (pid == 0) {
    int fd = open("/dev/null", O_RDWR);
    freopen("/dev/null", "w", stderr);
    setraw(fd, "/dev/null", 0);
    _exit(0);
  }
  CHECK_INT(waitpid(pid, &status, 0), pid);
  CHECK(WIFEXITED(status));
  CHECK_INT(WEXITSTATUS(status), 1);
}

/*
 * open_port(), termexit() and server_loop()
 */

static void test_open_port_opens_and_raws_the_device(void)
{
  struct termios t;

  port = strdup("/dev/ptmx");
  portfd = -1;
  open_port();
  CHECK(portfd >= 0);
  CHECK_INT(tcgetattr(portfd, &t), 0);
  CHECK_INT(t.c_lflag & ICANON, 0);
  close(portfd);
  portfd = -1;
}

static void test_open_port_missing_device_exits(void)
{
  pid_t pid;
  int status;

  fflush(stdout);
  pid = fork();
  if (pid == -1) { perror("fork"); exit(2); }
  if (pid == 0) {
    freopen("/dev/null", "w", stderr);
    port = strdup(tmppath("no-such-device"));
    open_port();
    _exit(0);
  }
  CHECK_INT(waitpid(pid, &status, 0), pid);
  CHECK(WIFEXITED(status));
  CHECK_INT(WEXITSTATUS(status), 1);
}

static void test_termexit_passes_status_through(void)
{
  pid_t pid;
  int status;

  fflush(stdout);
  pid = fork();
  if (pid == -1) { perror("fork"); exit(2); }
  if (pid == 0) {
    freopen("/dev/null", "w", stderr);
    ttyfd = open("/dev/ptmx", O_RDWR);
    termexit(3);
    _exit(0);
  }
  CHECK_INT(waitpid(pid, &status, 0), pid);
  CHECK(WIFEXITED(status));
  CHECK_INT(WEXITSTATUS(status), 3);
}

/* Two consecutive escapes on the console must leave the server loop */
static void test_server_loop_exits_on_double_escape(void)
{
  pid_t pid;
  int status, console[2], sv[2];
  char esc[2];

  esc[0] = 033; esc[1] = 033;
  if (pipe(console) == -1) { perror("pipe"); exit(2); }
  if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == -1)
    { perror("socketpair"); exit(2); }
  if (write(console[1], esc, 2) != 2) { perror("write esc"); exit(2); }

  fflush(stdout);
  pid = fork();
  if (pid == -1) { perror("fork"); exit(2); }
  if (pid == 0) {
    freopen("/dev/null", "w", stderr);
    alarm(10);			/* Don't hang the suite if the loop misbehaves */
    ttyfd = console[0];
    portfd = sv[0];
    memset(&oldterm, 0, sizeof(oldterm));
    server_loop();
    _exit(9);			/* server_loop must not return */
  }
  close(console[0]); close(console[1]);
  close(sv[0]); close(sv[1]);

  CHECK_INT(waitpid(pid, &status, 0), pid);
  CHECK(WIFEXITED(status));
  CHECK_INT(WEXITSTATUS(status), 0);
}

/* The loop must dispatch a command arriving on the serial line and write the
 * reply back out. The console stays silent, so the child is killed afterwards.
 */
static void test_server_loop_dispatches_a_command(void)
{
  pid_t pid;
  int status, console[2], sv[2];
  unsigned char msg[8], reply[16 + BLKSIZE];
  size_t len;
  ssize_t n;

  set_record(0, make_record("rec_loop", 1, 0x7e, 1));

  if (pipe(console) == -1) { perror("pipe"); exit(2); }
  if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == -1)
    { perror("socketpair"); exit(2); }

  len = build_cmd(msg, VTC_READ, 0, 0, 0, NULL, 1);
  if (write(sv[1], msg, len) != (ssize_t) len) { perror("write cmd"); exit(2); }

  fflush(stdout);
  pid = fork();
  if (pid == -1) { perror("fork"); exit(2); }
  if (pid == 0) {
    freopen("/dev/null", "w", stderr);
    alarm(10);			/* Don't hang the suite if the loop misbehaves */
    ttyfd = console[0];
    portfd = sv[0];
    server_loop();
    _exit(9);			/* server_loop must not return */
  }
  close(console[0]);
  close(sv[0]);

  /* Skip the wake-up return, then check the reply to the read command */
  n = read(sv[1], reply, sizeof(reply));
  while (n > 0 && reply[0] == '\r') {
    memmove(reply, reply + 1, (size_t) --n);
    if (n == 0) n = read(sv[1], reply, sizeof(reply));
  }
  CHECK(n >= 6);
  CHECK_INT(reply[0], VT_HDR1);
  CHECK_INT(reply[1], VT_HDR2);
  CHECK_INT(reply[2], VTC_READ);

  kill(pid, SIGTERM);
  CHECK_INT(waitpid(pid, &status, 0), pid);
  CHECK(WIFSIGNALED(status));
  CHECK_INT(WTERMSIG(status), SIGTERM);

  close(console[1]);
  close(sv[1]);
}

/*
 * Runner
 */

typedef void (*testfn)(void);

static void run(testfn fn, const char *name)
{
  vt_tests_run++;
  vt_current_test = name;
  printf("- %s\n", name);
  reset_state();
  fn();
}

#define RUN(fn) run(fn, #fn)

static void cleanup(void)
{
  char cmd[512];

  if (portfd > 2) close(portfd);
  snprintf(cmd, sizeof(cmd), "rm -rf %s", tmpdir);
  if (system(cmd) == -1) perror("cleanup");
}

int main(void)
{
  if (mkdtemp(tmpdir) == NULL) { perror("mkdtemp"); return 2; }
  if (getenv("VT_TEST_VERBOSE") == NULL)
    freopen("/dev/null", "w", stderr);	/* vtserver chatters on stderr */

  RUN(test_get_command_reads_read_cmd);
  RUN(test_get_command_rejects_bad_headers);
  RUN(test_get_command_rejects_bad_checksum);
  RUN(test_get_command_quick_needs_no_checksum);
  RUN(test_get_command_write_fills_inbuf);
  RUN(test_get_command_downloads_bootcode_to_odt);

  RUN(test_send_reply_plain_command);
  RUN(test_send_reply_read_includes_data_in_checksum);
  RUN(test_send_reply_quick_sends_bare_block);
  RUN(test_send_reply_quick_error_sends_one_octet);

  RUN(test_do_command_read_returns_block);
  RUN(test_do_command_read_past_end_is_eof);
  RUN(test_do_command_unknown_record_errors);
  RUN(test_do_command_unknown_command_errors);
  RUN(test_do_command_zeroread_detects_zero_block);
  RUN(test_do_command_zeroread_falls_back_to_read);
  RUN(test_do_command_quick_clears_command);
  RUN(test_do_command_write_persists_block);
  RUN(test_do_command_creates_missing_record_file);
  RUN(test_do_command_open_and_close);
  RUN(test_do_command_reuses_open_record);
  RUN(test_do_command_falls_back_to_read_only_open);
  RUN(test_do_command_reports_progress_at_100k);

  RUN(test_read_config_parses_port_and_records);
  RUN(test_read_config_missing_file_exits);

  RUN(test_setraw_puts_tty_in_raw_mode);
  RUN(test_setraw_on_non_tty_exits);

  RUN(test_open_port_opens_and_raws_the_device);
  RUN(test_open_port_missing_device_exits);
  RUN(test_termexit_passes_status_through);
  RUN(test_server_loop_exits_on_double_escape);
  RUN(test_server_loop_dispatches_a_command);

  reset_state();
  cleanup();

  printf("\n%d tests run, %d checks failed\n", vt_tests_run, vt_checks_failed);
  return (vt_checks_failed == 0) ? 0 : 1;
}
