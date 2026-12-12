# Working with file name templates

Most sites have specific formats for paths and file names or even switched to
the [BIDS](#BIDS) standard. LabRecorder makes it easier to file and name your
correctly by providing path and file name templates.

All variables (starting with `%`) are replaced with the corresponding field's
contents upon starting the recording.

Lets assume your institution requires your file to be saved in
`/mnt/server/studies/your_name/<participant_id>/<session>/<task>.xdf`.

You can let LabRecorder create the files and folders with the following
settings (configuration file keys are `highlighted`):

- `StudyRoot`=`/mnt/server/studies/your_name`
- File Name / Template: `%p/%s/%b.xdf`
- `SessionBlocks`=`"Task 1", "Resting State", "Task 2"`

Before recording, you only need to fill in the fields you're using.
The paths in the File Name Template are created automatically.

The final folder and file path are previewed in the `Saving to...` box (above
`16` in the screenshot).

## BIDS

[BIDS](https://bids.neuroimaging.io/) is a set of conventions for organizing
your research data.
Checking the `BIDS` checkbox (`10` in the screenshot) automatically generates
the correct File Name
Template depending on which variables you set in the fields below:

    sourcedata/sub-%p[/ses-%s]/%m/sub-%p[_ses-%s]_task-%b[_acq-%a][_run-%r]_<suffix>.xdf

- XDF is not a BIDS raw data format, so recordings go to `sourcedata/` by default.
  Uncheck `sourcedata/` (config: `BidsSourcedata=0`) to write `sub-...` directly
  under the study root.
- Session and acquisition are optional and are left out when empty. Set the run to
  `none` to leave the run out. The run is zero-padded to 2 digits (`BidsRunDigits`).
- `Datatype (%m)` is the folder (`eeg`, `beh`, ...). The suffix defaults to the
  datatype; set it for recordings such as `physio` (`beh/..._physio.xdf`).
- Labels may contain only letters and digits. LabRecorder warns before recording
  and can fix the names for you.

All templates may also contain `%datetime` (`2026-12-12T190509Z`), `%date`
(`2026-12-12`) and `%time` (`190509Z`), in UTC. They are resolved once when the
recording starts.

![LabRecorder Inputs](controls.png)
