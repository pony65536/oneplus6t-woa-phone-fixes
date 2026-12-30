$ErrorActionPreference = "Stop"
Add-Type -Path C:\WOA\tfadiag\playmon.cs
[PlayMon]::Run('{0.0.0.00000000}.{ba5b3555-aeef-4b52-b225-3c6ed363bcd2}', 'C:\WOA\tfadiag\play_test.out') | Out-Null
