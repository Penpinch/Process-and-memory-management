#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
#include <time.h>

#include "../headers/settings.h"
#include "../headers/process.h"
#include "../headers/queue.h"
#include "../headers/scheduler.h"
#include "../headers/memory.h"
#include "../headers/terminal.h"
#include "../headers/stadistics.h"

int main(void){
    // Full buffering: each cycle is written in one go. Must be the first thing done with stdout.
    setvbuf(stdout, NULL, _IOFBF, 1 << 16);

    Settings settings = defaultSettings();
    Memory memory;
    Scheduler scheduler;
    ProcessQueue new_processes;
    TerminalControl ctl;
    Statistics stats;
    int system_tick = 1; // simulation clock (advances by the time each turn uses)
    int cycle = 1;       // loop iteration, what the screen shows as "Cycle"
    int finished_processes = 0;

    srand((unsigned)time(NULL));
    resetCurrentPid();

    terminalControlInit(&ctl);
    if (!terminalConfigure(&settings)) {
        printf("Invalid configuration: default values are being used\n");
    }

    if (!memoryInit(&memory, settings)) {
        printf("There is not enough memory to start the simulation\n");
        return 1;
    }
    schedulerInit(&scheduler, settings.system_quantum);
    queueInit(&new_processes);
    statsInit(&stats, (size_t)memory.total_kb);

    for (;;) {
        terminalFrameBegin(&ctl, cycle, settings.algorithm);

        // A new process is generated only when nobody is waiting to enter
        if (isEmpty(&new_processes)) {
            Process *process = generateProcess(&settings, system_tick);
            if (process != NULL) {
                if (enqueue(&new_processes, process)) { statsRecordProcessGenerated(&stats); }
                else { processDestroy(&process); }
            }
        }

        // Admission: the process at the front enters memory, or keeps waiting for a gap
        Process *entering = NULL;
        bool placed = false;
        while (!isEmpty(&new_processes)) {
            Process *front = queueFront(&new_processes);
            if (!placeInMemory(&memory, front, settings.algorithm)) {
                statsRecordProcessRejected(&stats);
                entering = front;
                placed = false;
                break;
            }
            entering = dequeue(&new_processes);
            schedulerAddProcess(&scheduler, entering);
            placed = true;
        }

        if (scheduler.current_process == NULL) {
            Process *next = schedulerAttend(&scheduler);
            if (next != NULL) {
                next->state = RUNNING;
                scheduler.current_process = next;
            }
        }

        terminalShowEntering(entering, placed);
        //terminalShowMemory(&memory, scheduler.current_process, false);
        terminalShowAttending(scheduler.current_process);
        terminalShowQueue(&scheduler.ready_queue);

        // The turn
        int running_pid = (scheduler.current_process != NULL) ? scheduler.current_process->pid : 0;
        int remaining_before = (scheduler.current_process != NULL) ? scheduler.current_process->remaining_time : 0;
        SchedulerResults result = schedulerTick(&scheduler);

        long quantum_used_in_tick = 0;
        if (result != SCHEDULER_NO_PROCESSES) {
            quantum_used_in_tick = (remaining_before < scheduler.quantum) ? remaining_before : scheduler.quantum;
        }
        int tick_advance = (quantum_used_in_tick > 0) ? (int)quantum_used_in_tick : 1;
        int merged_holes = 0;

        if (result == SCHEDULER_QUANTUM_EXPIRED) {
            schedulerPreempt(&scheduler);
        } else if (result == SCHEDULER_PROCESS_FINISHED) {
            Process *done = schedulerTerminateProcess(&scheduler);
            if (done != NULL) {
                processSetFinish(done, system_tick + tick_advance); // also computes waiting_time
                statsRecordProcessCompleted(&stats, done->execution_time, done->waiting_time);
                memoryFree(&memory, done);

                int blocks_before = memory.block_count;
                memoryCondense(&memory);
                merged_holes = blocks_before - memory.block_count;

                processDestroy(&done);
                finished_processes++;
            }
        }

       /* terminalShowMemory(&memory, NULL, true);
        terminalShowTurnResult(result, running_pid, merged_holes);
        terminalFrameEnd();

        statsRecordCycle(&stats, &memory, quantum_used_in_tick);

        if (terminalWaitNextTick(&ctl) == TERMINAL_STOP) { break; }*/

        terminalShowMemory(&memory, NULL, true);
        terminalShowTurnResult(result, running_pid, merged_holes);

        statsRecordCycle(&stats, &memory, quantum_used_in_tick);
        terminalFrameEnd(&stats, &settings);

        if (terminalWaitNextTick(&ctl) == TERMINAL_STOP) { break; }

        system_tick += tick_advance;
        cycle++;
    }

    printf("\n==================================================\n");
    printf("Cycles: %d | Finished processes: %d | Context switches: %d\n",
           cycle, finished_processes, scheduler.context_switchs);
    statsPrintSummary(&stats);

    Process *pending;
    while ((pending = dequeue(&new_processes)) != NULL) { processDestroy(&pending); }

    memoryDestroy(&memory);
    schedulerDestroy(&scheduler);
    return 0;
}