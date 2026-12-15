#ifndef TERMINAL_H
#define TERMINAL_H

#include <stdbool.h>

#include "../headers/settings.h"
#include "../headers/queue.h"
#include "../headers/scheduler.h"
#include "../headers/memory.h"
#include "../headers/statistics.h"

#define TERMINAL_DELAY_DEFAULT 500   
#define TERMINAL_DELAY_STEP 100   
#define TERMINAL_DELAY_MAX 2000

typedef struct {
    int delay_ms;     // simulation speed
    bool step_mode;   // true: advances one cycle for each Enter
    bool refresh_mode; // true: redraw in the same place, false: preserve history
} TerminalControl;

typedef enum { TERMINAL_CONTINUE, TERMINAL_STOP, TERMINAL_NEW } TerminalAction;

const char *resultToString(SchedulerResults sch_results);

// One screen per cycle. Each call renders its section into an internal buffer
// (so it captures the state at that moment)
void terminalFrameBegin(const TerminalControl *ctl, int cycle, FitAlgorithm algorithm);
void terminalShowEntering(const Process *process, bool placed); // process == NULL: nobody
void terminalShowMemory(const Memory *m, const Process *running, bool after_turn);
void terminalShowAttending(const Process *running);
void terminalShowQueue(const ProcessQueue *queue);
void terminalShowTurnResult(SchedulerResults result, int pid, int merged_holes);
//void terminalFrameEnd();  draws everything at once
void terminalFrameEnd(const Statistics *stats, const Settings *settings); // draws everything at once

void terminalControlInit(TerminalControl *ctl);
TerminalAction terminalWaitNextTick(TerminalControl *ctl);

bool terminalConfigure(Settings *settings);

#endif