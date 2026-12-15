#define _DEFAULT_SOURCE

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include <stdarg.h>

#include "../headers/terminal.h"

#define KEY_POLL_MS 20

// Key presses and pauses
#ifdef _WIN32
    #include <windows.h>
    #include <conio.h>
    
    #define SLEEP_MS(ms) Sleep(ms)
    
    static bool keyPressed(void){ return _kbhit() != 0; }
    static int  readKey(void){ return _getch(); }
    static void terminalEnableRawMode(void) {}
    static void terminalDisableRawMode(void) {}

    #ifndef ENABLE_VIRTUAL_TERMINAL_PROCESSING
        #define ENABLE_VIRTUAL_TERMINAL_PROCESSING 0x0004
    #endif
    
    // true if the console understands ANSI escape sequences (colors, cursor movement)
    static bool terminalEnableAnsi(void){
        HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
        DWORD mode = 0;
        if(h == INVALID_HANDLE_VALUE || !GetConsoleMode(h, &mode)){ return false; } // output redirected
        if(mode & ENABLE_VIRTUAL_TERMINAL_PROCESSING){ return true; }
        return SetConsoleMode(h, mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING) != 0;
    }

    static void terminalSize(int *cols, int *rows){
        CONSOLE_SCREEN_BUFFER_INFO info;
        *cols = 0;
        *rows = 0;
        if(GetConsoleScreenBufferInfo(GetStdHandle(STD_OUTPUT_HANDLE), &info)){
            *cols = info.srWindow.Right - info.srWindow.Left + 1;
            *rows = info.srWindow.Bottom - info.srWindow.Top + 1;
        }
    }
#else
    #include <unistd.h>
    #include <termios.h>
    #include <fcntl.h>
    #include <signal.h>
    #include <sys/ioctl.h>

    #define SLEEP_MS(ms) usleep((useconds_t)(ms) * 1000)

    static struct termios g_orig_termios;
    static bool g_raw_active = false;
    static int  g_peek = -1;

    static void terminalDisableRawMode(){
        if(!g_raw_active){ return; }
        tcsetattr(STDIN_FILENO, TCSANOW, &g_orig_termios);
        g_raw_active = false;
    }

    static void onSignal(int sig){
        terminalDisableRawMode();
        signal(sig, SIG_DFL);
        raise(sig);
    }

    static void terminalEnableRawMode(){
        if(g_raw_active){ return; }
        if(tcgetattr(STDIN_FILENO, &g_orig_termios) == -1){ return; }

        struct termios raw = g_orig_termios;
        raw.c_lflag &= (tcflag_t)~(ICANON | ECHO);
        raw.c_cc[VMIN]  = 0;  // read() returns at once when there is no key (no O_NONBLOCK:
        raw.c_cc[VTIME] = 0;  // stdin and stdout share the file description, stdout would become non-blocking too)
        if(tcsetattr(STDIN_FILENO, TCSANOW, &raw) != 0){ return; }

        g_raw_active = true;
        atexit(terminalDisableRawMode);
        signal(SIGINT, onSignal);
        signal(SIGTERM, onSignal);
    }

    static bool keyPressed(){
        if(g_peek != -1){ return true; }
        unsigned char ch;
        if(read(STDIN_FILENO, &ch, 1) == 1){ g_peek = ch; return true; }
        return false;
    }

    static int readKey(){
        if(g_peek != -1){ int k = g_peek; g_peek = -1; return k; }

        unsigned char ch;
        for(ssize_t n = read(STDIN_FILENO, &ch, 1); n != 1; n = read(STDIN_FILENO, &ch, 1)){
            SLEEP_MS(KEY_POLL_MS);
        }
        return (int)ch;
    }

    // true if stdout is a real terminal that understands ANSI escape sequences
    static bool terminalEnableAnsi(void){
        const char *term = getenv("TERM");
        return isatty(STDOUT_FILENO) && term != NULL && strcmp(term, "dumb") != 0;
    }

    static void terminalSize(int *cols, int *rows){
        struct winsize ws;
        *cols = 0;
        *rows = 0;
        if(ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0){
            *cols = ws.ws_col;
            *rows = ws.ws_row;
        }
    }
#endif

void clearScreen(bool ansi){
    if(ansi){
        printf("\033[2J\033[H");
        fflush(stdout);
        return;
    }
#ifdef _WIN32
    system("cls");
#else
        printf("\n\n\n\n\n\n\n\n\n\n");
    fflush(stdout);
#endif
}

const char *resultToString(SchedulerResults sch_results){
    switch(sch_results){
        case SCHEDULER_NO_PROCESSES: return "No processes";
        case SCHEDULER_RUNNING: return "Running";
        case SCHEDULER_QUANTUM_EXPIRED: return "Quantum expired";
        case SCHEDULER_PROCESS_FINISHED: return "Process finished";
        default: return "Unknowd";
    }
}

// Data visualization

#define COLOR_RUNNING "\033[1;38;5;226m"  // yellow
#define COLOR_WAITING "\033[1;38;5;208m"  // orange
#define COLOR_HOLE    "\033[1;38;5;33m"   // blue
#define COLOR_STATUS  "\033[1;92m"        // bright green
#define COLOR_RESET   "\033[0m"

// Filled blocks: background color with black text (readable on any terminal theme).
#define BG_RUNNING "\033[48;5;226m\033[30m"
#define BG_WAITING "\033[48;5;208m\033[30m"
#define BG_HOLE    "\033[48;5;33m\033[30m"

#define FILLED_BLOCKS 1  // 1: blocks are filled rectangles; 0: only the brackets are colored

#define MEMORY_MAX_ROWS 4   // rows of blocks drawn per memory (keeps the screen height bounded)
#define QUEUE_MAX_ROWS 2
//#define FRAME_MIN_LINES 21  lines of a frame when every memory view and the queue use a single row
#define FRAME_MIN_LINES 33  // lines of a frame when every memory view and the queue use a single row
#define REFRESH_MIN_ROWS (FRAME_MIN_LINES + 5) // smaller windows keep scrolling: an in-place frame would not fit
#define INNER_MIN 52        // columns available inside the window frame
#define INNER_MAX 114
//#define BOX_WIDTH 35         keys box, borders included
#define STATUS_WIDTH 6      // "PAUSED"

typedef enum { STYLE_RUNNING, STYLE_WAITING, STYLE_HOLE } BlockStyle;

static char *g_buf = NULL;     // the whole frame is built here and written in one go
static size_t g_len = 0, g_cap = 0;
static char g_line[8192];      // the line being written (it gets its borders when it is closed)
static size_t g_line_len = 0;
static bool g_ansi = false;    // the terminal understands ANSI escape sequences
static bool g_refresh = false; // this frame redraws in place instead of scrolling
static int g_inner = 75;       // columns inside the frame; the frame itself is g_inner + 4 wide
static int g_memory_rows = MEMORY_MAX_ROWS; // rows of blocks allowed per memory view in this frame
static int g_queue_rows = QUEUE_MAX_ROWS;
static int g_sections = 0;
static int g_rows = 0;         // rows written in this frame, borders included
static int g_term_rows = 0;
static int g_status_col = 1;   // 1-based column where "PAUSED" is written
static int g_split = 25;       // width of the left column (statistics / legend)
static bool g_last_step_mode = false;
static bool g_last_refresh_mode = false;

// --- frame buffer (raw: no borders added)

static void rawAppend(const char *fmt, ...){
    va_list ap;
    for(;;){
        size_t room = g_cap - g_len;
        va_start(ap, fmt);
        int n = vsnprintf(g_buf != NULL ? g_buf + g_len : NULL, room, fmt, ap);
        va_end(ap);
        if(n < 0){ return; }
        if((size_t)n < room){ g_len += (size_t)n; return; }

        size_t new_cap = g_cap != 0 ? g_cap * 2 : 4096;
        while(new_cap - g_len <= (size_t)n){ new_cap *= 2; }
        char *tmp = (char*)realloc(g_buf, new_cap);
        if(tmp == NULL){ return; }
        g_buf = tmp;
        g_cap = new_cap;
    }
}

static void rawEol(void){
    rawAppend(g_refresh ? "\033[K\n" : "\n");
    g_rows++;
}

// A horizontal border. `junction` is the column of an extra '+' (where the keys box meets it), or -1.
static void rawBorder(int junction){
    int total = g_inner + 4;
    rawAppend("+");
    for(int col = 1; col < total - 1; col++){ rawAppend("%c", col == junction ? '+' : '-'); }
    rawAppend("+");
    rawEol();
}

// --- current line

static void bufAppend(const char *fmt, ...){
    va_list ap;
    va_start(ap, fmt);
    size_t room = sizeof g_line - g_line_len;
    int n = vsnprintf(g_line + g_line_len, room, fmt, ap);
    va_end(ap);
    if(n < 0){ return; }
    g_line_len += ((size_t)n < room) ? (size_t)n : room - 1;
}

static void bufRepeat(char c, int n){
    for(int i = 0; i < n; i++){ bufAppend("%c", c); }
}

// Columns the text takes on screen: ANSI escape sequences are not counted.
static int visibleLength(const char *s, size_t n){
    int count = 0;
    for(size_t i = 0; i < n; i++){
        if(s[i] == '\033'){
            i++;
            if(i < n && s[i] == '['){
                i++;
                while(i < n && !(s[i] >= '@' && s[i] <= '~')){ i++; } // up to the final byte
            }
            continue;
        }
        count++;
    }
    return count;
}

// Closes the current line: left border, text, padding up to `width` columns, then `tail`.
static void closeLine(int width, const char *tail){
    int pad = width - visibleLength(g_line, g_line_len);
    rawAppend("| ");
    rawAppend("%.*s", (int)g_line_len, g_line);
    if(pad > 0){ rawAppend("%*s", pad, ""); }
    rawAppend("%s", tail);
    rawEol();
    g_line_len = 0;
}

static void bufEol(void){ closeLine(g_inner, " |"); }

static void bufBracket(BlockStyle style, bool opening){
    if(g_ansi){
        const char *color = style == STYLE_RUNNING ? COLOR_RUNNING : style == STYLE_WAITING ? COLOR_WAITING : COLOR_HOLE;
        bufAppend("%s%c%s", color, opening ? '[' : ']', COLOR_RESET);
    } else {
        char open = style == STYLE_RUNNING ? '{' : style == STYLE_HOLE ? '(' : '[';
        char close = style == STYLE_RUNNING ? '}' : style == STYLE_HOLE ? ')' : ']';
        bufAppend("%c", opening ? open : close);
    }
}

static void bufBlock(BlockStyle style, const char *text, int cells){
    int len = (int)strlen(text);
    int inner = cells - 2;
    if(inner < len){ inner = len; }
    int pad_left = (inner - len) / 2;
    int pad_right = inner - len - pad_left;

    char fill = ' ';
    if(!g_ansi){ fill = style == STYLE_RUNNING ? '#' : style == STYLE_HOLE ? '.' : '='; }

    bool filled = g_ansi && FILLED_BLOCKS;
    if(filled){
        const char *bg = style == STYLE_RUNNING ? BG_RUNNING : style == STYLE_WAITING ? BG_WAITING : BG_HOLE;
        bufAppend("%s[", bg);
    } else { bufBracket(style, true); }

    bufRepeat(fill, pad_left);
    bufAppend("%s", text);
    bufRepeat(fill, pad_right);

    if(filled){ bufAppend("]%s", COLOR_RESET); }
    else { bufBracket(style, false); }
}

static void sectionBreak(void){ // a divider between sections, never before the first one
    if(g_sections++ > 0){ rawBorder(-1); }
}

void terminalFrameBegin(const TerminalControl *ctl, int cycle, FitAlgorithm algorithm){
    int cols, rows;
    terminalSize(&cols, &rows);
    g_inner = (cols > 0 ? cols : 80) - 5;
    if(g_inner < INNER_MIN){ g_inner = INNER_MIN; }
    if(g_inner > INNER_MAX){ g_inner = INNER_MAX; }
    g_split = g_inner / 2 - 1; // the right column gets the rest of the inner width
    g_term_rows = rows;
    g_refresh = ctl->refresh_mode && g_ansi;
    g_last_step_mode = ctl->step_mode;
    g_last_refresh_mode = ctl->refresh_mode;
    g_len = 0;
    g_line_len = 0;
    g_rows = 0;
    g_sections = 0;

    g_memory_rows = MEMORY_MAX_ROWS;
    g_queue_rows = QUEUE_MAX_ROWS;
    if(g_refresh && rows > 0){
        int extra = rows - FRAME_MIN_LINES - 4; // margin: the "+N" messages may add a line each, and the step prompt another
        if(extra < 0){ extra = 0; }
        g_memory_rows = 1 + extra / 3;
        g_queue_rows = 1 + extra / 3;
        if(g_memory_rows > MEMORY_MAX_ROWS){ g_memory_rows = MEMORY_MAX_ROWS; }
        if(g_queue_rows > QUEUE_MAX_ROWS){ g_queue_rows = QUEUE_MAX_ROWS; }
    }

    rawAppend(g_refresh ? "\033[H" : "\n\n"); // scrolling mode: two blank lines between cycles
    rawBorder(-1);
    bufAppend("SIMULATION  |  Cycle %d  |  %s", cycle, algorithm == BEST_FIT ? "Best-fit" : "First-fit");
    bufEol();
    g_status_col = 3 + g_inner - STATUS_WIDTH; // last columns of the header line, inside the frame
    g_sections = 1;
}

void terminalShowEntering(const Process *process, bool placed){
    sectionBreak();
    bufAppend("Enter process: ");
    if(process == NULL){ bufAppend("NO ONE"); }
    else {
        bufAppend("[%d,%d,%d]", process->pid, process->memory_required, process->remaining_time);
        if(!placed){ bufAppend("  waiting for a gap"); }
    }
    bufEol();
}

void terminalShowMemory(const Memory *m, const Process *running, bool after_turn){
    sectionBreak();
    int width = g_inner;

    long used = 0;
    for(int i = 0; i < m->block_count; i++){
        if(m->blocks[i].process != NULL){ used += m->blocks[i].size; }
    }

    char left[64], right[32];
    if(after_turn){ snprintf(left, sizeof left, "MEMORY (after turn)"); }
    else { snprintf(left, sizeof left, "MEMORY (%d KB)", m->total_kb); }
    snprintf(right, sizeof right, "[Used: %.1f%%]", 100.0 * (double)used / m->total_kb);
    int gap = width - (int)strlen(left) - (int)strlen(right);
    bufAppend("%s%*s%s", left, gap < 1 ? 1 : gap, "", right);
    bufEol();

    int row_used = 0, rows = 1, prev_edge = 0, hidden = 0;
    long cumulative = 0;

    for(int i = 0; i < m->block_count; i++){
        const Block *b = &m->blocks[i];
        char text[48];
        BlockStyle style;

        if(b->process == NULL){
            snprintf(text, sizeof text, "%d", b->size);
            style = STYLE_HOLE;
        } else {
            snprintf(text, sizeof text, "%d,%d,%d", b->process->pid, b->size, b->process->remaining_time);
            style = (b->process == running) ? STYLE_RUNNING : STYLE_WAITING;
        }

        cumulative += b->size;
        int edge = (int)(cumulative * width / m->total_kb);
        int cells = edge - prev_edge;
        prev_edge = edge;

        int len = (int)strlen(text);
        int min_cells = len + 2;
        if(cells < min_cells){ cells = min_cells; }

        if(row_used + cells > width){
            int room = width - row_used;
            if(room >= min_cells){
                cells = room; // earlier blocks needed extra room for their text: shrink this one to stay in the row
            } else {
                if(rows >= g_memory_rows){ hidden = m->block_count - i; break; }
                bufEol();
                rows++;
                row_used = 0;
                if(cells > width){ cells = width; }
            }
        }

        bufBlock(style, text, cells);
        row_used += cells;
    }
    if(hidden > 0){
        char more[32];
        snprintf(more, sizeof more, " ... +%d blocks", hidden);
        if(row_used + (int)strlen(more) > width){ bufEol(); }
        bufAppend("%s", more);
    }
    bufEol();
}

void terminalShowAttending(const Process *running){
    sectionBreak();
    bufAppend("Attending: ");
    if(running == NULL){ bufAppend("none (CPU idle)"); }
    else {
        char number[16];
        snprintf(number, sizeof number, "%d", running->pid);
        bufBlock(STYLE_RUNNING, number, (int)strlen(number) + 4);
    }
    bufEol();
}

void terminalShowQueue(const ProcessQueue *queue){
    sectionBreak();
    int width = g_inner;

    bufAppend("RR Queue  (next -> last)");
    bufEol();
    if(isEmpty(queue)){ bufAppend("empty"); }

    int col = 0, rows = 1, shown = 0;
    for(const Node *n = queue->front; n != NULL; n = n->next){
        char number[16];
        snprintf(number, sizeof number, "%d", n->process->pid);
        int chip = (int)strlen(number) + 4;
        int cells = chip + (n->next != NULL ? 2 : 0);

        if(col + cells > width){
            if(rows >= g_queue_rows){ break; }
            bufEol();
            col = 0;
            rows++;
        }
        bufBlock(STYLE_WAITING, number, chip);
        if(n->next != NULL){ bufAppend("->"); }
        col += cells;
        shown++;
    }
    if(shown < queue->size){
        char more[32];
        snprintf(more, sizeof more, " ... +%d", queue->size - shown);
        if(col + (int)strlen(more) > width){ bufEol(); }
        bufAppend("%s", more);
    }
    bufEol();
}

void terminalShowTurnResult(SchedulerResults result, int pid, int merged_holes){
    switch(result){
        case SCHEDULER_PROCESS_FINISHED:
            bufAppend("Process %d finished  |  holes condensed: ", pid);
            if(merged_holes > 0){ bufAppend("yes (%d -> 1)", merged_holes + 1); }
            else { bufAppend("no"); }
            break;
        case SCHEDULER_QUANTUM_EXPIRED:
            bufAppend("Process %d quantum expired  |  back to the RR queue", pid);
            break;
        case SCHEDULER_NO_PROCESSES:
            bufAppend("CPU idle");
            break;
        default:
            bufAppend("Process %d running", pid);
            break;
    }
    bufEol();
}

static void legendItem(BlockStyle style, const char *label){
    bufBlock(style, "", 5);
    bufAppend(" %s", label);
}

// Closes a two-column row: the left cell is what is in g_line, the right cell is `right`.
static void twoColumnEol(const char *right){
    int pad = g_split - visibleLength(g_line, g_line_len);
    int right_width = g_inner - g_split - 2;

    rawAppend("| ");
    rawAppend("%.*s", (int)g_line_len, g_line);
    if(pad > 0){ rawAppend("%*s", pad, ""); }
    rawAppend("| ");
    rawAppend("%-*.*s", right_width, right_width, right);
    rawAppend(" |");
    rawEol();
    g_line_len = 0;
}

// Bottom of the window: live statistics on the left, configuration on the right.
static void showLiveStatsAndSettings(const Statistics *stats, const Settings *settings){
    char left[8][32];
    char right[5][32];

    snprintf(left[0], sizeof left[0], "Cycle: %d", stats->total_cycles);
    snprintf(left[1], sizeof left[1], "Attended: %d   Gen: %d", stats->processes_completed, stats->processes_generated);
    snprintf(left[2], sizeof left[2], "Rejected: %d  Holes: %d", stats->processes_rejected, stats->current_holes);
    snprintf(left[3], sizeof left[3], "Mem: %.1f%%  avg: %.1f%%", stats->current_memory_usage_pct, stats->avg_memory_usage_pct);
    snprintf(left[4], sizeof left[4], "Peak: %zu / %zu KB", stats->peak_used_kb, stats->total_memory_kb);
    snprintf(left[5], sizeof left[5], "Avg wait: %.2f cycles", stats->avg_waiting_time);
    snprintf(left[6], sizeof left[6], "CPU active: %ld cycles", stats->total_quantum_served);
    snprintf(left[7], sizeof left[7], "Frag. avg: %.2f%%", stats->avg_external_fragmentation_pct);

    snprintf(right[0], sizeof right[0], "Memory: %d MB (%d KB)", settings->memory_size, settings->memory_size * 1024);
    snprintf(right[1], sizeof right[1], "Max mem/process: %d KB", settings->max_memory_process);
    snprintf(right[2], sizeof right[2], "System quantum: %d", settings->system_quantum);
    snprintf(right[3], sizeof right[3], "Max quantum/process: %d", settings->max_quantum_process);
    snprintf(right[4], sizeof right[4], "Algorithm: %s", settings->algorithm == BEST_FIT ? "Best-fit" : "First-fit");

    bufAppend("STATISTICS (live)");
    twoColumnEol("CONFIGURATION");
    rawBorder(g_split + 2);

    for(int i = 0; i < 8; i++){
        bufAppend("%s", left[i]);
        twoColumnEol(i < 5 ? right[i] : "");
    }
}

// Bottom of the window: color legend on the left, keys on the right. Shown once per frame.
static void showLegendAndKeys(){
    legendItem(STYLE_RUNNING, "Running");
    twoColumnEol("[r]Screen [s]Step [n]New");

    legendItem(STYLE_WAITING, "Waiting (RR)");
    twoColumnEol("[p] Pause    [+/-] Speed");

    legendItem(STYLE_HOLE, "Hole");
    twoColumnEol("[Enter] Step [q] Quit");
}

static void showHeaderBadge(const char *label, bool active){
#ifdef _WIN32
    if(g_ansi && g_rows >= 2){
        HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
        CONSOLE_SCREEN_BUFFER_INFO info;
        if(h != INVALID_HANDLE_VALUE && GetConsoleScreenBufferInfo(h, &info)){
            COORD saved = info.dwCursorPosition;
            SHORT target_y = saved.Y - (SHORT)(g_rows - 1);
            if(target_y >= 0){
                COORD target = { (SHORT)(g_status_col - 1), target_y };
                SetConsoleCursorPosition(h, target);
                if(active){ printf("%s%-6s%s", COLOR_STATUS, label, COLOR_RESET); }
                else { printf("      "); }
                fflush(stdout);
                SetConsoleCursorPosition(h, saved);
            }
        }
        return;
    }
    if(active){
        printf("\n%s\n", label);
        fflush(stdout);
    }
#else
    bool header_visible = g_rows >= 2 && (g_term_rows <= 0 || g_rows <= g_term_rows - 1);

    if(g_ansi && header_visible){
        printf("\033" "7");
        printf("\033[%dA\033[%dG", g_rows - 1, g_status_col);
        if(active){ printf("%s%-6s%s", COLOR_STATUS, label, COLOR_RESET); }
        else { printf("      "); }
        printf("\033" "8");
    } else if(active && !g_ansi){
        printf("\n%s\n", label);
    }
    fflush(stdout);
#endif
}

void terminalFrameEnd(const Statistics *stats, const Settings *settings){
    int junction = g_split + 2;

    rawBorder(-1); // divider between the simulation and the bottom blocks
    showLiveStatsAndSettings(stats, settings);
    rawBorder(junction);
    showLegendAndKeys();
    rawBorder(junction);

    if(g_refresh){ rawAppend("\033[J"); } // erase whatever the previous frame left below
    fwrite(g_buf, 1, g_len, stdout);
    fflush(stdout);
    if(g_last_step_mode){ showHeaderBadge("STEPS", true); }
    else if(g_last_refresh_mode){ showHeaderBadge("SCREEN", true); }
}

static void showPaused(bool paused){
    showHeaderBadge("PAUSED", paused);
}

// Control

void terminalControlInit(TerminalControl *ctl){
    g_ansi = terminalEnableAnsi();
    ctl->delay_ms = TERMINAL_DELAY_DEFAULT;
    ctl->step_mode = false;
    ctl->refresh_mode = g_ansi;
}

static TerminalAction waitResume(TerminalControl *ctl){
    showPaused(true);

    for(;;){
        int k = readKey();
        if(k == 'p' || k == 'P'){ showPaused(false); return TERMINAL_CONTINUE; }
        if(k == 'q' || k == 'Q'){ return TERMINAL_STOP; }
        if(k == 'n' || k == 'N'){ showPaused(false); return TERMINAL_NEW; }
        if(k == 's' || k == 'S'){ ctl->step_mode = !ctl->step_mode; }
        if(k == 'r' || k == 'R'){
            ctl->refresh_mode = g_ansi && !ctl->refresh_mode;
            if(ctl->refresh_mode){ clearScreen(g_ansi); }
            showPaused(true);
        }
        if(k == '+'){
            ctl->delay_ms -= TERMINAL_DELAY_STEP;
            if(ctl->delay_ms < 0){ ctl->delay_ms = 0; }
        }
        if(k == '-'){
            ctl->delay_ms += TERMINAL_DELAY_STEP;
            if(ctl->delay_ms > TERMINAL_DELAY_MAX){ ctl->delay_ms = TERMINAL_DELAY_MAX; }
        }
    }
}

/*
KEYS:
  Enter (step-by-step mode) : next cycle
  s : toggles between step-by-step and automatic
  + : faster    - : slower
  p : pause     n : new     q : end simulation
*/

TerminalAction terminalWaitNextTick(TerminalControl *ctl){
    fflush(stdout);
    terminalEnableRawMode();

    if(ctl->step_mode){
        showHeaderBadge("STEPS", true);
        for(;;){
            int k = readKey();
            if(k == 'q' || k == 'Q'){ return TERMINAL_STOP; }
            if(k == 'n' || k == 'N'){ terminalDisableRawMode(); return TERMINAL_NEW; }
            if(k == 's' || k == 'S'){ 
                ctl->step_mode = false; 
                showHeaderBadge("STEPS", false);
                if(ctl->refresh_mode){ showHeaderBadge("SCREEN", true); }
                break; 
            }
            if(k == 'r' || k == 'R'){
                ctl->refresh_mode = g_ansi && !ctl->refresh_mode;
                if(ctl->refresh_mode){ clearScreen(g_ansi); }
            }
            if(k == '\n' || k == '\r'){ return TERMINAL_CONTINUE; }
        }
    }

    int waited = 0;
    for(;;){
        if(keyPressed()){
            switch(readKey()){
                case 'q': case 'Q':
                    return TERMINAL_STOP;
                case 'n': case 'N':
                    terminalDisableRawMode();
                    return TERMINAL_NEW;
                case 's': case 'S':
                    ctl->step_mode = true;
                    showHeaderBadge("STEPS", true);
                    return TERMINAL_CONTINUE;
                case 'p': case 'P': {
                    TerminalAction act = waitResume(ctl);
                    if(act != TERMINAL_CONTINUE){
                        if(act == TERMINAL_NEW){ terminalDisableRawMode(); }
                        return act;
                    }
                    if(ctl->refresh_mode){ showHeaderBadge("SCREEN", true); }
                    break;
                }
                case 'r': case 'R':
                    ctl->refresh_mode = g_ansi && !ctl->refresh_mode;
                    if(ctl->refresh_mode){ clearScreen(g_ansi); }
                    showHeaderBadge("SCREEN", ctl->refresh_mode);
                    break;
                case '+':
                    ctl->delay_ms -= TERMINAL_DELAY_STEP;
                    if(ctl->delay_ms < 0){ ctl->delay_ms = 0; }
                    break;
                case '-':
                    ctl->delay_ms += TERMINAL_DELAY_STEP;
                    if(ctl->delay_ms > TERMINAL_DELAY_MAX){ ctl->delay_ms = TERMINAL_DELAY_MAX; }
                    break;
                default: break;
            }
        }
        if(waited >= ctl->delay_ms){ break; }
        SLEEP_MS(KEY_POLL_MS);
        waited += KEY_POLL_MS;
    }
    return TERMINAL_CONTINUE;
}

//Settings

static bool readLine(char *buf, size_t size){
    if(fgets(buf, (int)size, stdin) == NULL){ return false; }
    if(strchr(buf, '\n') == NULL){ // line longer than the buffer: discard the rest
        int c;
        while((c = getchar()) != '\n' && c != EOF){}
    }
    return true;
}

static bool isBlank(const char *line){ return line[0] == '\n' || line[0] == '\r' || line[0] == '\0'; }

static bool parseInt(const char *text, long *out){
    char *end;
    long value = strtol(text, &end, 10);
    if(end == text){ return false; }
    while(*end == ' ' || *end == '\t'){ end++; }
    if(*end != '\n' && *end != '\r' && *end != '\0'){ return false; } // trailing garbage ("12abc")
    *out = value;
    return true;
}

// Integer >= min and <= max. Enter keeps the current value.
static int askInt(const char *label, int current, int min, int max){
    char line[64];

    for(;;){
        if(max == INT_MAX){ printf("%s: ", label); }
        else { printf("%s: ", label); }
        fflush(stdout);

        if(!readLine(line, sizeof line)){ return current; }
        if(isBlank(line)){ return current; }

        long value;
        if(parseInt(line, &value) && value >= min && value <= max){ return (int)value; }
        printf("  Invalid value: Enter an integer between %d and %d\n", min, max);
    }
}

static int askMemorySize(int current){
    char line[64];

    for(;;){
        printf("Memory size: ");
        fflush(stdout);

        if(!readLine(line, sizeof line)){ return current; }
        if(isBlank(line)){ return current; }

        long value;
        if(parseInt(line, &value) && (value == 1 || value == 4 || value == 8)){ return (int)value; }
        printf("  Invalid value: only 1, 4, or 8 are permitted\n");
    }
}

static FitAlgorithm askAlgorithm(FitAlgorithm current){
    char line[64];

    for(;;){
        printf("Placement algorithm: ");
        fflush(stdout);

        if(!readLine(line, sizeof line)){ return current; }
        if(isBlank(line)){ return current; }

        long value;
        if(parseInt(line, &value) && value == 1){ return FIRST_FIT; }
        if(parseInt(line, &value) && value == 2){ return BEST_FIT; }
        printf("  Invalid value: enter 1 or 2.\n");
    }
}

static void printConfigTable(const Settings *s, int max_mem_allowed){
    printf("+-------------------------------------+----------------------+-----------------------+\n");
    printf("| Parameter                           | Current              | Allowed               |\n");
    printf("+-------------------------------------+----------------------+-----------------------+\n");
    printf("| 1. Memory size (MB)                 | %-20d | 1, 4 or 8             |\n", s->memory_size);
    printf("| 2. Max memory per process (KB)      | %-20d | 1 - %-17d |\n",
           s->max_memory_process > max_mem_allowed ? max_mem_allowed : s->max_memory_process,
           max_mem_allowed);
    printf("| 3. System quantum (cycles)          | %-20d | 1 - %s               |\n", s->system_quantum, "any");
    printf("| 4. Max quantum per process          | %-20d | 1 - %s               |\n", s->max_quantum_process, "any");
    printf("| 5. Placement algorithm              | %-20s | 1=FirstFit 2=BestFit  |\n",
           s->algorithm == BEST_FIT ? "Best-fit" : "First-fit");
    printf("+-------------------------------------+----------------------+-----------------------+\n");
    printf("(Press Enter to keep the current value)\n\n");
    fflush(stdout);
}

bool terminalConfigure(Settings *settings){
    clearScreen(g_ansi);
    printConfigTable(settings, settings->memory_size * 1024);

    int mem = askMemorySize(settings->memory_size);

    int max_kb = mem * 1024; // a process can't be bigger than the memory
    int current_p = settings->max_memory_process > max_kb ? max_kb : settings->max_memory_process;
    int max_p = askInt("Maximum memory size per process", current_p, 1, max_kb);;

    int sys_q = askInt("System quantum", settings->system_quantum, 1, INT_MAX);
    int max_q = askInt("Maximum processing quantum per process", settings->max_quantum_process, 1, INT_MAX);
    FitAlgorithm algorithm = askAlgorithm(settings->algorithm);

    if(!changeSettings(settings, sys_q, max_p, max_q, mem)){ return false; }
    settings->algorithm = algorithm;
    return true;
}