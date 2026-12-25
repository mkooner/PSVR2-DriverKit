# Copyright 2026, Mehrab Kooner
# SPDX-License-Identifier: BSL-1.0
#
# Goes into another program's console and presses Ctrl+C or a key there: how a program without a window is asked to end on
# Windows (monado-service ends on a key). For driverkit-common.ps1's Send-Console; exit code 0 or Windows' error code.

#Requires -Version 5.1
param ([ValidateSet('CtrlC', 'Key')] [string] $What = 'Key', [Parameter(Mandatory = $true)] [int] $Id)
. "$PSScriptRoot\driverkit-common.ps1"
Import-DkNative
[Environment]::Exit($(if ($What -eq 'Key') { [DkNative]::Key($Id) } else { [DkNative]::CtrlC($Id) }))
