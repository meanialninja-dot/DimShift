# DimShift v1.0 - $0 Launch Checklist (GitHub + Ko-fi)

## Step 1: Create Your GitHub Repo
1. Go to https://github.com/new and create a public repository named `dimshift` (leave README/.gitignore/license unchecked).
2. Extract `DimShift-v1.0-GitHub-Launch-Kit.zip` into `D:\dimshift`.
3. Open PowerShell inside `D:\dimshift` and push:
   ```powershell
   cd D:\dimshift
   git init -b main
   git add .
   git commit -m "DimShift v1.0"
   git remote add origin https://github.com/meanialninja-dot/dimshift.git
   git push -u origin main
   git tag v1.0.0
   git push origin v1.0.0
   ```

## Step 2: Wait for Green Checkmark (~1 minute)
Open https://github.com/meanialninja-dot/dimshift/actions. Once it turns green, `DimShift-v1.0.0-win64.zip` is live at https://github.com/meanialninja-dot/dimshift/releases.

## Step 3: VirusTotal + Microsoft Defender
1. Download `DimShift-v1.0.0-win64.zip`, extract `DimShift.exe`, and scan it at https://www.virustotal.com/.
2. Paste the VirusTotal link + `https://ko-fi.com/meanialninjadot` into your `v1.0.0` GitHub Release notes.
3. Submit `DimShift.exe` at https://www.microsoft.com/en-us/wdsi/filesubmission as a Software developer.
