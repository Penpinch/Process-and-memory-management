# Process and Memory Manager

## Project Structure

```
Process-and-memory-management/
├── headers/
│   ├── memory.h
│   ├── process.h
│   ├── queue.h
│   ├── scheduler.h
│   ├── settings.h
│   ├── statistics.h
│   └── terminal.h
├── src/
│   ├── memory.c
│   ├── process.c
│   ├── queue.c
│   ├── scheduler.c
│   ├── settings.c
│   ├── statistics.c
│   ├── terminal.c
│   └── main.c
└── README.md
```

## Clone

```bash
git clone https://github.com/Penpinch/Process-and-memory-management.git

cd Process-and-memory-management/
```

or using SSH
```bash
git clone git@github.com:Penpinch/Process-and-memory-management.git

cd Process-and-memory-management/
```

## Compile

### Linux:

```bash
gcc src/main.c src/memory.c src/process.c src/queue.c src/scheduler.c src/settings.c src/statistics.c src/terminal.c -o Manager
```

### Windows:

```powershell
gcc src/main.c src/memory.c src/process.c src/queue.c src/scheduler.c src/settings.c src/statistics.c src/terminal.c -o Manager.exe
```

## Run

### Linux:

Once compiled, run the program using:

```bash
./Manager
```

### Windows:

```powershell
.\Manager.exe
```

## Technologies Used

* C programming language.
* Git and GitHub.
