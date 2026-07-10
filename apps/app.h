#pragma once

#include "egos.h"
#include "syscall.h"

#define workdir_ino (*(int*)(SHELL_WORK_DIR))
#define workdir     ((char*)(SHELL_WORK_DIR + sizeof(int)))
