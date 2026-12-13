/* Copyright (C) 2026 Chokri Hammedi (blue0x1) <https://github.com/blue0x1> */
/* ps4gpu: Windows display driver for the PS4 GPU (AMD Liverpool/Neo, 1002:9924) */
#pragma once
#include <ntddk.h>
#include <dispmprt.h>
NTSTATUS DxgkInitializeDisplayOnlyDriver(PDRIVER_OBJECT, PUNICODE_STRING, PKMDDOD_INITIALIZATION_DATA);
