param(
    [Parameter(Mandatory)] [string] $English,
    [Parameter(Mandatory)] [string] $Chinese,
    [Parameter(Mandatory)] [string] $Helper
)

# Keep the translated rows in private tables with identical layouts. The client
# and service can then insert temporary rows without parsing MSI format strings.
$ErrorActionPreference = 'Stop'
$installer = New-Object -ComObject WindowsInstaller.Installer
$db = $installer.OpenDatabase($Chinese, 1)
$translation = $installer.OpenDatabase($English, 0)
$stage = Split-Path -Parent $English
foreach ($table in 'Dialog','Control','RadioButton','ActionText','Error','UIText','LaunchCondition') {
    $name = "TfEnglish$table.idt"
    $translation.Export($table, $stage, $name)
    # Rename only the table in the IDT header. Preserve the original bytes of
    # every field, including the license RTF and embedded line breaks.
    $file = Join-Path $stage $name
    $bytes = [Text.Encoding]::Latin1
    $parts = [IO.File]::ReadAllText($file, $bytes) -split "`r`n", 3
    if (!$parts[2].StartsWith("$table`t")) { throw "Unexpected IDT layout for $table" }
    $parts[2] = 'TfEnglish' + $parts[2]
    [IO.File]::WriteAllText($file, ($parts -join "`r`n"), $bytes)
    $db.Import($stage, $name)
}

# The downgrade rule must be identical. Only its description may change.
foreach ($table in 'LaunchCondition','TfEnglishLaunchCondition') {
    $view = $db.OpenView("SELECT * FROM $table")
    $view.Execute()
    $row = $view.Fetch()
    if ($row.StringData(1) -cne 'NOT WIX_DOWNGRADE_DETECTED' -or $view.Fetch()) {
        throw "Unexpected MSI launch conditions in $table"
    }
    $view.Close()
}

function Add-MsiStream([string] $table, [string] $name, [string] $path) {
    $view = $db.OpenView("SELECT * FROM $table")
    $view.Execute()
    $record = $installer.CreateRecord(2)
    $record.StringData(1) = $name
    $record.SetStream(2, $path)
    $view.Modify(1, $record)
    $view.Close()
}

Add-MsiStream Binary ToneFerryLanguage $Helper
function Add-MsiRow([string] $table, [object[]] $values) {
    $view = $db.OpenView("SELECT * FROM $table")
    $view.Execute()
    $row = $installer.CreateRecord($values.Length)
    for ($i = 0; $i -lt $values.Length; $i++) {
        $value = $values[$i]
        if ($value -is [int]) { $row.IntegerData($i + 1) = $value }
        elseif ($null -ne $value) { $row.StringData($i + 1) = $value }
    }
    $view.Modify(1, $row)
    $view.Close()
}

Add-MsiRow Dialog @('LanguageDlg',50,50,270,108,7,'ToneFerry Preview','Chinese','Chinese','Cancel')
Add-MsiRow Control @('LanguageDlg','Prompt','Text',15,13,240,16,3,$null,
    '选择安装语言 / Select setup language',$null,$null)
Add-MsiRow Control @('LanguageDlg','Chinese','PushButton',15,36,115,21,3,$null,'简体中文','English',$null)
Add-MsiRow Control @('LanguageDlg','English','PushButton',140,36,115,21,3,$null,'English','Cancel',$null)
Add-MsiRow Control @('LanguageDlg','Cancel','PushButton',165,76,90,18,3,$null,'取消 / Cancel','Chinese',$null)
Add-MsiRow ControlEvent @('LanguageDlg','Cancel','EndDialog','Exit','1',1)
Add-MsiRow InstallUISequence @('LanguageDlg','UILevel = 5',1)

# The UI client and elevated execution service have separate MSI sessions.
# Pass only the language choice. The action always uses the built-in English tables.
$view = $db.OpenView("SELECT * FROM Property WHERE Property='SecureCustomProperties'")
$view.Execute()
$row = $view.Fetch()
$row.StringData(2) = $row.StringData(2) + ';TF_ENGLISH'
$view.Modify(2, $row)
$view.Close()
Add-MsiRow ControlEvent @('LanguageDlg','English','[TF_ENGLISH]','1','1',1)
Add-MsiRow ControlEvent @('LanguageDlg','Chinese','[TF_ENGLISH]','0','1',1)
foreach ($button in 'Chinese','English') {
    Add-MsiRow ControlEvent @('LanguageDlg',$button,'EndDialog','Return','1',2)
}
Add-MsiRow CustomAction @('TfApplyEnglish',1,'ToneFerryLanguage','apply_english')
Add-MsiRow InstallUISequence @('TfApplyEnglish','TF_ENGLISH = "1"',2)
Add-MsiRow InstallExecuteSequence @('TfApplyEnglish','TF_ENGLISH = "1"',2)
$db.Commit()
