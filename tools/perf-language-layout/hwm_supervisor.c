/* Tiny Linux HWM supervisor; one exact fixture child, no shell. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <limits.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern char **environ;
static volatile sig_atomic_t stop_signal;
enum { WAIT_LOST=-1, WAIT_TIMEOUT=0, WAIT_REAPED=1, WAIT_STOP=2 };
struct sample { int status; struct rusage ru; };

static void request_stop(int sig) { if (!stop_signal) stop_signal=sig; }
static int64_t ns_now(void) {
    struct timespec t;
    if (clock_gettime(CLOCK_MONOTONIC,&t)<0 || t.tv_sec<0 ||
        (uintmax_t)t.tv_sec>(uintmax_t)(INT64_MAX/1000000000LL-32)) return -1;
    return (int64_t)t.tv_sec*1000000000LL+t.tv_nsec;
}
static int small_pause(void) {
    const struct timespec s={0,10000000L};
    return nanosleep(&s,NULL)==0 || errno==EINTR ? 0 : -1;
}
static int wait_once(pid_t child,struct sample *s) {
    pid_t p=wait4(child,&s->status,WNOHANG,&s->ru);
    if (p==0 || (p<0 && errno==EINTR)) return WAIT_TIMEOUT;
    if (p!=child || !(WIFEXITED(s->status)||WIFSIGNALED(s->status))) return WAIT_LOST;
    return WAIT_REAPED;
}
static int wait_until(pid_t child,int64_t end,int interruptible,struct sample *s) {
    for (;;) {
        int r;
        int64_t now;
        if (interruptible && stop_signal) return WAIT_STOP;
        r=wait_once(child,s);
        if (r!=WAIT_TIMEOUT) return r;
        now=ns_now();
        if (now<0) return WAIT_LOST;
        if (now>=end) return WAIT_TIMEOUT;
        if (small_pause()<0) return WAIT_LOST;
    }
}
/* Only call while direct child is owned and NOT reaped, and wait identity is
 * known; an ECHILD/invalid status is never an excuse to signal. */
static int cleanup(pid_t child,struct sample *s) {
    int r=wait_once(child,s);
    if (r!=WAIT_TIMEOUT) return r;
    const int signals[2]={SIGTERM,SIGKILL};
    const int seconds[2]={1,2};
    for (int i=0;i<2;++i) {
        int64_t now=ns_now();
        if (now<0) return WAIT_LOST;
        if (kill(child,signals[i])<0 && errno!=ESRCH) return WAIT_LOST;
        r=wait_until(child,now+(int64_t)seconds[i]*1000000000LL,0,s);
        if (r!=WAIT_TIMEOUT) return r;
    }
    return WAIT_TIMEOUT;
}
static int token(const char *s,size_t limit) {
    size_t n=strlen(s);
    if (!n || n>limit) return 0;
    for (size_t i=0;i<n;++i) {
        unsigned char c=(unsigned char)s[i];
        if (!((c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='-'||c=='_')) return 0;
    }
    return 1;
}
static int parse_u(const char *s,uintmax_t *out) {
    uintmax_t x=0;
    if (!*s || (*s=='0' && s[1])) return 0;
    for (;*s;++s) {
        unsigned char c=(unsigned char)*s;
        if (c<'0'||c>'9') return 0;
        unsigned d=(unsigned)(c-'0');
        if (x>(UINTMAX_MAX-d)/10) return 0;
        x=x*10+d;
    }
    *out=x; return 1;
}
static int private_dir(int fd) {
    struct stat st;
    return fd>2 && fstat(fd,&st)==0 && S_ISDIR(st.st_mode) &&
           st.st_uid==getuid() && (st.st_mode&0077)==0;
}
static int checked_binary(int fd,uintmax_t dev,uintmax_t ino,uintmax_t size,struct stat *st) {
    unsigned char h[20];
    if (fd<=2 || fstat(fd,st)<0 || !S_ISREG(st->st_mode) ||
        st->st_uid!=getuid() || (st->st_mode&(0022|S_ISUID|S_ISGID))!=0 || (st->st_mode&0100)==0 ||
        (uintmax_t)st->st_dev!=dev || (uintmax_t)st->st_ino!=ino || st->st_size<=0 ||
        (uintmax_t)st->st_size!=size) return 0;
    if (pread(fd,h,sizeof h,0)!=(ssize_t)sizeof h) return 0;
    return h[0]==0x7f && h[1]=='E' && h[2]=='L' && h[3]=='F' &&
           h[4]==2 && h[5]==1 && (h[16]==2||h[16]==3) && h[17]==0 &&
           h[18]==62 && h[19]==0;
}
static long self_current_rss(void) {
    /* Numeric self-only stable context, not an exact workload peak. */
    FILE *f=fopen("/proc/self/smaps_rollup","r");
    char b[256];
    long v=-1;
    if (!f) return -1;
    while (fgets(b,sizeof b,f)) {
        long x; char unit[8];
        if (sscanf(b,"Rss: %ld %7s",&x,unit)==2 && x>0 && strcmp(unit,"kB")==0) {
            v=x; break;
        }
    }
    fclose(f);
    return v;
}
static void child_error(void) {
    const char msg[]="FIXTURE_EXEC_FAILED\n";
    (void)write(STDERR_FILENO,msg,sizeof msg-1);
    _exit(127);
}

int main(int argc,char **argv) {
    /* argv: private-stage-token attempt-token cpp|rust|control mode N dev ino size.
     * No executable path, arbitrary arguments, or shell command accepted. */
    if (argc!=9 || strncmp(argv[1],"native-hwm-",11)!=0 || !token(argv[1],48) ||
        !token(argv[2],64)) return 1;
    const char *home=getenv("HOME"), *path=getenv("PATH"), *lang=getenv("LANG"), *lc=getenv("LC_ALL");
    if (!home || home[0]!='/' || !path || strcmp(path,"/usr/bin:/bin") ||
        !lang || strcmp(lang,"C") || !lc || strcmp(lc,"C")) return 1;
    size_t envn=0;
    while (environ[envn]) ++envn;
    if (envn!=4) return 1;
    uintmax_t dev,ino,size;
    if (!parse_u(argv[6],&dev)||!parse_u(argv[7],&ino)||!parse_u(argv[8],&size)||!ino) return 1;
    const int control=strcmp(argv[3],"control")==0;
    const char *filename=NULL;
    if (control) {
        if ((strcmp(argv[4],"empty")&&strcmp(argv[4],"touch8")) || strcmp(argv[5],"0") ||
            size<20 || size>1048576) return 1;
        filename="bench-control";
    } else {
        if ((strcmp(argv[4],"aos")&&strcmp(argv[4],"flat")) ||
            (strcmp(argv[5],"100")&&strcmp(argv[5],"1000")&&strcmp(argv[5],"10000"))) return 1;
        if (strcmp(argv[3],"cpp")==0 && size==26328) filename="bench-cpp";
        else if (strcmp(argv[3],"rust")==0 && size==470768) filename="bench-rust";
        else if (strcmp(argv[3],"zig")==0 && size==3862280) filename="bench-zig";
        else return 1;
    }
    char base[4096],homeenv[4096];
    int nb=snprintf(base,sizeof base,"%s/language-layout.elMJAY",home);
    int nh=snprintf(homeenv,sizeof homeenv,"HOME=%s",home);
    if (nb<0 || (size_t)nb>=sizeof base || nh<0 || (size_t)nh>=sizeof homeenv) return 1;
    umask(0077);
    const int dflags=O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC;
    int basefd=open(base,dflags);
    if (!private_dir(basefd)) return 1;
    int stagefd=openat(basefd,argv[1],dflags);
    if (!private_dir(stagefd)) return 1;
    int trialfd=openat(stagefd,argv[2],dflags);
    if (!private_dir(trialfd)) return 1;
    int execfd=openat(control?stagefd:basefd,filename,O_RDONLY|O_NOFOLLOW|O_CLOEXEC);
    struct stat execst;
    if (!checked_binary(execfd,dev,ino,size,&execst)) return 1;
    int outfd=openat(trialfd,"stdout",O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0600);
    int errfd=openat(trialfd,"stderr",O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0600);
    int infd=open("/dev/null",O_RDONLY|O_CLOEXEC);
    if (outfd<=2 || errfd<=2 || infd<=2) return 1;
    /* Driver invokes helper with close_fds=True and these same 4 variables. All our opened fds CLOEXEC. */
    char *const childenv[]={"PATH=/usr/bin:/bin",homeenv,"LANG=C","LC_ALL=C",NULL};
    char *const benchargv[]={(char*)filename,argv[4],argv[5],"64",NULL};
    char *const controlargv[]={(char*)filename,argv[4],NULL};
    struct sigaction sa;
    memset(&sa,0,sizeof sa); sa.sa_handler=request_stop;
    if (sigemptyset(&sa.sa_mask)<0 || sigaction(SIGTERM,&sa,NULL)<0 || sigaction(SIGINT,&sa,NULL)<0) return 1;
    struct sigaction childsa;
    memset(&childsa,0,sizeof childsa); childsa.sa_handler=SIG_DFL;
    if (sigemptyset(&childsa.sa_mask)<0 || sigaction(SIGCHLD,&childsa,NULL)<0) return 1;
    sigset_t unblocked;
    if (sigemptyset(&unblocked)<0 || sigaddset(&unblocked,SIGCHLD)<0 ||
        sigaddset(&unblocked,SIGTERM)<0 || sigaddset(&unblocked,SIGINT)<0 ||
        sigprocmask(SIG_UNBLOCK,&unblocked,NULL)<0) return 1;
    /* Explicit context before fork, separate from child peak. */
    long current=self_current_rss();
    struct rusage parentru;
    long parentmax=getrusage(RUSAGE_SELF,&parentru)==0?parentru.ru_maxrss:-1;
    struct sample s;
    memset(&s,0,sizeof s);
    if (stop_signal) return 128+stop_signal;
    int64_t start=ns_now();
    if (start<0) return 1;
    pid_t child=fork();
    if (child<0) return 1;
    if (child==0) {
        if (sigaction(SIGTERM,&childsa,NULL)<0 || sigaction(SIGINT,&childsa,NULL)<0 ||
            dup2(infd,STDIN_FILENO)<0 || dup2(outfd,STDOUT_FILENO)<0 || dup2(errfd,STDERR_FILENO)<0)
            child_error();
        fexecve(execfd,control?controlargv:benchargv,childenv);
        child_error();
    }
    close(infd);close(outfd);close(errfd);close(execfd);close(trialfd);close(stagefd);close(basefd);
    int64_t end=start+25000000000LL;
    int r=wait_until(child,end,1,&s);
    if (r==WAIT_LOST) {
        fputs("SUPERVISOR_OWNERSHIP_UNKNOWN\n",stderr); return 125;
    }
    int caught=stop_signal;
    int timed=(r==WAIT_TIMEOUT);
    if (r==WAIT_STOP || r==WAIT_TIMEOUT) {
        if (cleanup(child,&s)!=WAIT_REAPED) {
            fputs("SUPERVISOR_REAP_UNCONFIRMED\n",stderr); return 125;
        }
    } else {
        /* Terminal status obtained; no further signaling. Late observation is not pass. */
        int64_t at=ns_now();
        if (at<0) return 125;
        if (at>end) timed=1;
    }
    if (!caught) caught=stop_signal;
    int childcode=WIFEXITED(s.status)?WEXITSTATUS(s.status):128+WTERMSIG(s.status);
    int rc=timed?124:caught?128+caught:childcode==0&&s.ru.ru_maxrss>0?0:1;
    printf("SUPERVISOR_HWM,%d,%d,%ld,%ld,%ld,%" PRIuMAX ",%" PRIuMAX ",%" PRIuMAX "\n",
           rc,childcode,s.ru.ru_maxrss,current,parentmax,
           (uintmax_t)execst.st_dev,(uintmax_t)execst.st_ino,(uintmax_t)execst.st_size);
    if (fflush(stdout)==EOF && rc==0) rc=1;
    if (!rc && stop_signal) rc=128+stop_signal;
    return rc;
}
