/*
 * Virtual tape driver - copyright 1998 Warren Toomey	wkt@cs.adfa.edu.au
 *
 * $Revision: 2.3.1.5 $
 * $Date: 2001/04/04 02:57:28 $
 *
 *
 * This program sits on a serial line, receives `tape' commands from a
 * PDP-11, and returns the results of those command to the other machine.
 * It was designed to allow 7th Edition UNIX to be installed on to a
 * machine without a tape drive.
 *
 * Much of the functionality of the tape protocol has been designed but
 * not yet implemented.
 *
 * Commands look like the following:
 *
 *	  +----+----+-----+------+----+----+---+----+
 *	  | 31 | 42 | cmd | rec# | blk|num | ck|sum |
 *	  +----+----+-----+------+----+----+---+----+
 *
 * Each box is an octet. The block number is a 16-bit value, with the
 * low-order octet first. Any data that is transmitted (in either direction)
 * comes as 512 octets between the block number and the checksum. The
 * checksum is a bitwise-XOR of octet pairs, excluding the checksum itself.
 * I.e checksum octet 1 holds 31 XOR cmd XOR blklo [ XOR odd data octets ], and
 * checksum octet 2 holds 42 XOR rec# XOR blkhi [ XOR even data octets ].
 *
 * A write command from the client has 512 octets of data. Similarly, a read
 * command from the server to the client has 512 octets of data. 
 *
 *
 * The Protocol
 * ------------
 *
 * The protocol is stateless. Commands are read, zeroread, quickread, write,
 * open and close.
 *
 * The record number holds the fictitious tape record which is requested.
 * The server keeps one disk file per record. The block number holds the
 * 512-octet block number within the record.
 *
 * Assumptions: a read on a record without a previous open implies the open.
 * A command on a new record will close any previously opened record.
 * There is only one outstanding client request at any time.
 *
 * The client sends a command to the server. The server returns the command,
 * possibly with 512 octets of data, to the client. The top four bits of the
 * command octet hold the return error value. All bits off indicates no error.
 * If an error occurred, including EOF, no data octets are returned on a read
 * command.
 *
 * If the client receives a garbled return command, it will resend the command.
 * Therefore, the server must cope with this.
 *
 * The exception command to all of this is the QUICK read command. Here,
 * the server responds with one octet followed by 512 data octets. If the
 * octet is zero, data will be sent. Otherwise, the octet contains an
 * error value in the top four bits (including EOF), and no data is sent.
 * There are no command replies or checksums. This makes it useful only
 * to load one record by hand at bootstrap.

 * If the client requests a ZEROREAD, and if the server detects that the
 * block requested is all zeroes, then the returned message has cmd=ZEROREAD
 * and _no_ data octets. However, if any octet in the block non-zero, then
 * the server sends back a cmd=READ message with the 512-octets of data.
 *
 */

#include <sys/types.h>
#include <stdarg.h>
#include <stdio.h>
#include <fcntl.h>
#include <termios.h>
#include <unistd.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>

/* Commands sent in both directions */
struct vtcmd {
  unsigned char hdr1;		/* Header, 31 followed by 42 (decimal) */
  unsigned char hdr2;
  unsigned char cmd;		/* Command, one of VTC_XXX below */
  				/* Error comes back in top 4 bits */
  unsigned char record;		/* Record we're accessing */
  unsigned char blklo;		/* Block number, in lo/hi format */
  unsigned char blkhi;
  unsigned char sum0;		/* 16-bit checksum */
  unsigned char sum1;		/* 16-bit checksum */
};

/* Header octets */
#define VT_HDR1		31
#define VT_HDR2		42

/* Commands available */
#define VTC_QUICK	0	/* Quick read, no cksum sent */
#define VTC_OPEN	1	/* Open the requested record */
#define VTC_CLOSE	2	/* Close the requested record */
#define VTC_READ	3	/* Read requested block from record */
#define VTC_WRITE	4	/* Write requested block from record */
#define VTC_ZEROREAD	6	/* Zero read, return no data if all zeroes */

/* Errors returned */
#define VTE_NOREC	1	/* No such record available */
#define VTE_OPEN	2	/* Can't open requested block */
#define VTE_CLOSE	3	/* Can't close requested block */
#define VTE_READ	4	/* Can't read requested block */
#define VTE_WRITE	5	/* Can't write requested block */
#define VTE_NOCMD	6	/* No such command */
#define VTE_EOF		7	/* End of file: no blocks left to read */

#define BLKSIZE		512

/* Static things */
extern int errno;		/* Error from system calls etc. */
struct vtcmd vtcmd;		/* Command from client */
struct vtcmd vtreply;		/* Reply to client */
char inbuf[BLKSIZE];		/* Input buffer */
char *port = NULL;		/* Device for serial port */
int portfd;			/* File descriptor for the port */
int ttyfd=0;			/* File descriptor for the console */
int recfd = -1;			/* File descriptor for the in-use record */
int lastrec = -2;		/* Last record used */
char *recname[256];		/* Up to 256 records on the tape */
struct termios oldterm;		/* Original terminal settings */

/* This array holds the bootstrap code, which we can enter via ODT
 * at the BOOTSTART address.
 */
#define BOOTSTART 0140000
int bootcode[]= {
	0010706, 005003, 0012701, 0177560, 012704, 0140106, 0112400, 0100406,
	0105761, 000004, 0100375, 0110061, 000006, 0000770, 0005267, 0000052,
	0004767, 000030, 0001403, 0012703, 006400, 0005007, 0012702, 0001000,
	0004767, 000010, 0110023, 0005302, 001373, 0000746, 0105711, 0100376,
	0116100, 000002, 0000207, 0025037, 000000, 0000000, 0177777
};
int havesentbootcode=1;		/* Don't send it unless user asks on cmd line */


/* Print an error message, along with the reason for the last
 * failed system call, and exit.
 */
void fatal(const char *fmt, ...)
{
  va_list ap;

  va_start(ap, fmt);
  vfprintf(stderr, fmt, ap);
  va_end(ap);
  fprintf(stderr, ": %s\n", strerror(errno));
  exit(1);
}

/* Single octet and single block transfers on the serial line */
void read_octet(void *ptr)
{
  read(portfd, ptr, 1);
}

void write_octet(const void *ptr)
{
  write(portfd, ptr, 1);
}

void read_block()
{
  int i;

  for (i = 0; i < BLKSIZE; i++) read_octet(&inbuf[i]);
}

void write_block()
{
  int i;

  for (i = 0; i < BLKSIZE; i++) write_octet(&inbuf[i]);
}

/* Set the two checksum halves to cover a command's header octets */
void sum_header(struct vtcmd *v, unsigned char *sum0, unsigned char *sum1)
{
  *sum0 = VT_HDR1 ^ v->cmd ^ v->blklo;
  *sum1 = VT_HDR2 ^ v->record ^ v->blkhi;
}

/* XOR the odd and even octets of the block into the checksum halves */
void sum_block(unsigned char *sum0, unsigned char *sum1)
{
  int i;

  for (i = 0; i < BLKSIZE; i += 2) {
    *sum0 ^= inbuf[i]; *sum1 ^= inbuf[i + 1];
  }
}

/* Send a formatted command down to ODT */
void odt_send(const char *fmt, ...)
{
  char bootbuf[40];
  va_list ap;

  va_start(ap, fmt);
  vsnprintf(bootbuf, sizeof(bootbuf), fmt, ap);
  va_end(ap);
  write(portfd, bootbuf, strlen(bootbuf));
}

/* Echo the octets sent by ODT until the given octet arrives */
void odt_wait_for(char want)
{
  char ch;

  while (1) { read_octet(&ch); putc(ch, stdout); if (ch == want) break; }
}

/* Report every 100K of data transferred */
void report_progress(int offset, const char *what)
{
  if (offset && (offset % 102400) == 0)
    fprintf(stderr, "\r\n%dK %s\r\n", offset / 1024, what);
}


/* Get a command from the client.
 * If a command is received, returns 1,
 * otherwise return 0.
 */
int get_command(struct vtcmd *v)
{
  int i,loc;
  unsigned char sum0, sum1;

  /* Get a valid command from the client */
  read_octet(&v->hdr1);

  /* Send down the bootstrap code to ODT if we see an @ sign */
  if ((havesentbootcode==0) && (v->hdr1 == '@')) {
    for (i=0,loc=BOOTSTART;i<(sizeof(bootcode)/sizeof(int));i++,loc+=2) {
	odt_send("L %06o\r", loc);
	odt_wait_for('@');		/* wait for current value to print */
	odt_send("D %06o\r", bootcode[i]);
	odt_wait_for('@');		/* and suck up ODT's own output */
    }
    odt_send("L %06o\n", BOOTSTART); odt_wait_for('@');
    odt_send("S\n"); odt_wait_for('S');
    havesentbootcode=1; return(0);
  }

  if (v->hdr1 != VT_HDR1) { write(1,&v->hdr1, 1); return(0); }
  read_octet(&v->hdr2);
  if (v->hdr2 != VT_HDR2) { write(1,&v->hdr2, 1); return(0); }

  read_octet(&v->cmd); read_octet(&v->record);
  read_octet(&v->blklo); read_octet(&v->blkhi);

  /* Calc. the cksum to date */
  sum_header(v, &sum0, &sum1);

  /* All done if a quick read */
  if (v->cmd == VTC_QUICK) return(1);

  /* Retrieve the block if a WRITE cmd */
  if (v->cmd == VTC_WRITE) { read_block(); sum_block(&sum0, &sum1); }

  /* Get the checksum */
  read_octet(&(v->sum0));
  read_octet(&(v->sum1));

  /* Try again on a bad checksum */
  if ((sum0 != v->sum0) || (sum1 != v->sum1))
    { fputc('e',stderr); return(0); }

  return(1);
}


/* Reply has been mostly initialised by do_command */
void send_reply()
{
  if ((vtcmd.cmd)==VTC_QUICK) {     /* Only send buffer on a quick read */
    write_octet(&vtreply.cmd);
    if (vtreply.cmd!=VTC_QUICK) return;	/* Must have been an error */
    write_block();
    return;
  }

  /* Calculate the checksum */
  sum_header(&vtreply, &vtreply.sum0, &vtreply.sum1);

			/* Data only on a read with no errors */
  if (vtreply.cmd == VTC_READ) sum_block(&vtreply.sum0, &vtreply.sum1);

  /* Transmit the reply */
  write_octet(&vtreply.hdr1);
  write_octet(&vtreply.hdr2);
  write_octet(&vtreply.cmd);
  write_octet(&vtreply.record);
  write_octet(&vtreply.blklo);
  write_octet(&vtreply.blkhi);

  if (vtreply.cmd == VTC_READ) write_block();

  write_octet(&vtreply.sum0);
  write_octet(&vtreply.sum1);
}


#define seterror(x)	vtreply.cmd |= (x<<4);

/* The modes tried, in order, when opening a tape record */
struct openmode {
  int flags;
  mode_t mode;
  char *desc;
};
struct openmode openmode[] = {
  { O_RDWR,			0,	"read-write" },
  { O_RDONLY,			0,	"read-only" },
  { O_RDWR|O_CREAT|O_TRUNC,	0600,	"as a new file" }
};

/* Actually do the command sent to us */
void do_command()
{
  int record, block, i, m, offset;

  /* First, copy the command to the reply */
  memcpy(&vtreply, &vtcmd, sizeof(vtcmd));

  record = vtcmd.record; block = (vtcmd.blkhi << 8) + vtcmd.blklo;
  offset = block * BLKSIZE;

  /* Open the record if not already open */
  if (record != lastrec) {
    if (recname[record] == NULL) {
	fprintf(stderr,"No such tape record %d\r\n",record);
	seterror(VTE_NOREC); return;
    }

    for (i= -1, m=0; m < (sizeof(openmode)/sizeof(openmode[0])); m++) {
      i = open(recname[record], openmode[m].flags, openmode[m].mode);
      if (i>=0) {
	 fprintf(stderr,"\nOpened %s %s\r\n ", recname[record],
							openmode[m].desc);
	 break;
      }
    }
    if (i<0) {
	fprintf(stderr,"Cannot open %s: %s\r\n",recname[record],strerror(errno));
	seterror(VTE_NOREC); return;
    }

    close(recfd);
    recfd = i; lastrec = record;
  }

  switch (vtcmd.cmd) {
    case VTC_OPEN:  break;
    case VTC_CLOSE: close(recfd); lastrec = -1; break;

    case VTC_QUICK: vtreply.cmd=0;	/* No errors yet */
    case VTC_ZEROREAD: 
    case VTC_READ:  
		    i= lseek(recfd, offset, SEEK_SET);
      		    if (i==-1)
      		      { fprintf(stderr," EOF\r\n"); seterror(VTE_EOF); return; }
   		    i = read(recfd, &inbuf, BLKSIZE);
      		    if (i == 0)
      		      { fprintf(stderr," EOF\r\n"); seterror(VTE_EOF); return; }
      		    if (i == -1) { seterror(VTE_READ); return; }

				/* Determine if the entire block is zero */
		    if (vtcmd.cmd==VTC_ZEROREAD) {
		      for (i=0;i<BLKSIZE;i++) if (inbuf[i]!=0) break;
		      if (i==BLKSIZE) vtreply.cmd=VTC_ZEROREAD;
		      else vtreply.cmd=VTC_READ;
		    }

		    report_progress(offset, "sent");
		    fputc('r',stderr);
      		    break;

    case VTC_WRITE: i= lseek(recfd, offset, SEEK_SET);
      		    if (i==-1)
      		      { fprintf(stderr," seek error\r\n");
			seterror(VTE_WRITE); return;
		      }
		    i = write(recfd, &inbuf, BLKSIZE);
      		    if (i < 1) { seterror(VTE_WRITE); return; }
		    report_progress(offset, "received");
		    fputc('w',stderr);
      	 	    break;

    default:	    fputc('?',stderr);
   		    seterror(VTE_NOCMD);
  }
  fflush(stderr);
}

/* The configuration file is .vtrc. The first line holds the name
 * of the serial device. The following lines hold the filenames which
 * are the successive tape records. Lines starting with a hash are ignored.
 * Files are not opened unless they are referenced by a client's command.
 */
void read_config()
{
  FILE *in;
  char *c;
  int i, cnt = 0, donesystem=0;

  in = fopen(".vtrc", "r");
  if (in == NULL) fatal("Error opening .vtrc config file");
  while (cnt != 256) {
    if (feof(in)) break;
    c = fgets(inbuf, BLKSIZE - 2, in);
    if (feof(in)) break;

    if (c == NULL) fatal("Error reading .vtrc config file");
    if (inbuf[0] == '#') continue;

    inbuf[strlen(inbuf) - 1] = '\0';	/* Remove training newline */

    if (donesystem == 0) {
	fprintf(stderr,"Running command %s\n\n",inbuf);
	system(inbuf); donesystem=1; continue;
    }

    if (port == NULL) {
      port = (char *) malloc(strlen(inbuf) + 2);
      strcpy(port, inbuf); continue;
    }

    recname[cnt] = (char *) malloc(strlen(inbuf) + 2);
    strcpy(recname[cnt], inbuf); cnt++;
  }
  fprintf(stderr,"Tape records are:\n");
  for (i=0; i<cnt; i++) fprintf(stderr,"  %2d %s\n", i, recname[i]);
  fprintf(stderr,"\n");

  fclose(in);
}

/* Use POSIX terminal commands to
 * set the serial line to raw mode.
 */
void setraw(int fd, char *portname, int dosave)
{
  struct termios t;

  /* Get the device's terminal attributes */
  if (tcgetattr(fd, &t) == -1) fatal("Error getting %s attributes", portname);
  if (dosave) memcpy(&oldterm,&t,sizeof(t));	/* Save the old settings */

  /* Set raw - code stolen from 4.4BSD libc/termios.c */
  t.c_iflag &= ~(IMAXBEL | IXOFF | INPCK | BRKINT | PARMRK | ISTRIP |
		 INLCR | IGNCR | ICRNL | IXON | IGNPAR);
  t.c_iflag |= IGNBRK;
  t.c_oflag &= ~OPOST;
  t.c_lflag &= ~(ECHO | ECHOE | ECHOK | ECHONL | ICANON | ISIG | IEXTEN |
		 NOFLSH | TOSTOP | PENDIN);
  t.c_cflag &= ~(CSIZE | PARENB);
  t.c_cflag |= CS8 | CREAD;
  t.c_cc[VMIN] = 1;
  t.c_cc[VTIME] = 0;

  /* Set the device's terminal attributes */
  if (tcsetattr(fd, TCSANOW, &t) == -1) fatal("Error setting %s attributes", portname);
}

/* Reset the terminal settings and
 * exit the process
 */
void termexit(int how)
{
  tcsetattr(ttyfd, TCSANOW, &oldterm);
  exit(how);
}


/* Open the named port and set it to raw mode.
 * Someone else deals with such things as
 * baud rate, clocal and crtscts.
 */
void open_port()
{
  fprintf(stderr,"Opening port %s .... ", port); fflush(stderr);
  portfd = open(port, O_RDWR);
  if (portfd == -1) fatal("Error opening device %s", port);
  fprintf(stderr,"Port open\n");
  setraw(portfd,port,0);
}

void server_loop()
{
  char ch;
  int i;
  int esc_num=0;
  int in_tape_mode=0;		/* Are we in tape mode or console mode */
  fd_set fdset;

  ch='\r'; write(portfd,&ch,1);	/* Send a \r to wake ODT up if it is there */
  FD_ZERO(&fdset);
  while (1) {
    FD_SET(ttyfd, &fdset);
    FD_SET(portfd, &fdset);	/* Wait for chars in stdin or serial line */

    i=select(portfd+1, &fdset, NULL, NULL, NULL);
    if (i<1) continue;

				/* Console input */
    if (FD_ISSET(ttyfd, &fdset)) {
	read(ttyfd,&ch,1);
	if (!in_tape_mode) {
	  if (ch=='') esc_num++;	/* Exit when two ESCs consecutively */
	  else esc_num=0;
	  if (esc_num==2) termexit(0);
	  write(portfd,&ch,1);
	}
    }
				/* Get a command from the client */
    if (FD_ISSET(portfd, &fdset)) {
      if (get_command(&vtcmd)==0) { in_tape_mode=0; continue; }

      in_tape_mode=1;
      do_command();		/* Do the command */
      send_reply();		/* Send the reply */
    }
  }
}



int main(int argc, char *argv[])
{
  fprintf(stderr,"Virtual tape server, $Revision: 2.3.1.5 $ \n");

  if ((argc==2) && (!strcmp(argv[1], "-odt"))) havesentbootcode=0;
  read_config(); open_port();
  setraw(ttyfd,"standard input",1); 
  server_loop();
  exit(0);
}
