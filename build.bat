@echo off
cl /nologo /O2 /MT /EHsc /DUNICODE /D_UNICODE main.cpp /Fe:RamCleaner.exe /link /SUBSYSTEM:WINDOWS /MANIFEST:EMBED "/MANIFESTUAC:level='requireAdministrator' uiAccess='false'" user32.lib gdi32.lib advapi32.lib psapi.lib dwmapi.lib pdh.lib gdiplus.lib
