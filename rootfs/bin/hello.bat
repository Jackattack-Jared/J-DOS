@ECHO OFF
IF "%1"=="" GOTO usage
ECHO Hello, %1! You are running %OS%.
GOTO :EOF
:usage
ECHO Usage: HELLO yourname
