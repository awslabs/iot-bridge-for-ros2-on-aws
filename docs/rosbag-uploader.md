# ROS bag uploader

Node `/aws_iot_bridge/rosbag_uploader` (component `aws_iot_bridge::RosbagUploaderNode`).

Gets recent robot data off a robot and into [Amazon S3](https://docs.aws.amazon.com/AmazonS3/latest/userguide/Welcome.html)
on demand, triggered by an [AWS IoT Command](https://docs.aws.amazon.com/iot/latest/developerguide/iot-remote-command.html).
It does **not** record: continuous recording is stock rosbag2; this node drives rosbag2's native
**snapshot** capability and uploads the result through a
[presigned URL](https://docs.aws.amazon.com/AmazonS3/latest/userguide/PresignedUrlUploadObject.html),
so the robot holds no AWS credentials beyond its certificate. It gets you the data leading up to a
fault without sending someone to the robot, and without having to reproduce the fault.

A typical exchange:

```mermaid
sequenceDiagram
    autonumber
    participant Op as Operator or<br/>application
    participant Cmd as AWS IoT Commands
    participant RU as ROS Bag<br/>Uploader Node
    participant Rec as rosbag2 recorder<br/>(snapshot mode)
    participant S3 as Amazon S3

    Op->>Cmd: StartCommandExecution<br/>(snapshot_and_upload, presigned PUT URL)
    Cmd-->>RU: Request
    RU->>Rec: ~/snapshot
    Rec-->>RU: Snapshot response: success
    Rec-->>RU: write_split event:<br/>closed bag file
    Note right of RU: Checks the bag is in an<br/>allowlisted directory
    RU->>S3: HTTPS PUT to presigned URL
    S3-->>RU: 200 OK
    RU-->>Cmd: SUCCEEDED
    Op->>Cmd: GetCommandExecution
    Cmd-->>Op: SUCCEEDED (bag is in S3)
```

## Operations

It offers three operations, which a Command payload names like services of the node,
`/aws_iot_bridge/rosbag_uploader/<operation>`, with the fields in `request`. They are not ROS
services (`ros2 service list` does not show them): only IoT Commands reach them, and they need no
allowlist entry. Their names follow the node's namespace, so a bridge launched under `/robot1` has
`/robot1/aws_iot_bridge/rosbag_uploader/...`.

| Operation | Role | `request` |
| --- | --- | --- |
| `snapshot_and_upload` | **Primary**: one-shot incident capture. Calls the recorder's `~/snapshot` service to flush its rolling buffer to an MCAP bag, then uploads that exact file. | `{ s3_presigned_url, delete_after_upload, recorder_node }` |
| `list` | Find the bags to upload: the bag files in the [bag directories](#bag-directories), newest first, with their paths, sizes and times. See [Listing bags](#listing-bags). | `{ max_bags, response_s3_presigned_url }`, both optional |
| `upload` | Upload a specific, already-existing bag, by a `bag_path` that `list` gives. | `{ s3_presigned_url, bag_path, delete_after_upload }` |

For example:

```json
{
  "ros_service": "/aws_iot_bridge/rosbag_uploader/snapshot_and_upload",
  "request": {
    "s3_presigned_url": "https://...",
    "delete_after_upload": true
  }
}
```

The demo stack has Commands for all three (see [Creating the IoT Commands](services-bridge.md#creating-the-iot-commands)).

- **`recorder_node`** (optional, default `/rosbag2_recorder`, the name of `ros2 bag record`) names
  the recorder to snapshot, for a robot whose recorder has another name or namespace, or that has
  several. It must be an absolute node name. The bridge waits up to 10 s for that node's snapshot
  service and events to be available.
- **Only S3, only bags, only from the bag directories.** `s3_presigned_url` must be a presigned
  Amazon S3 URL (`https`, an S3 endpoint host, a signature in the query); S3-compatible stores and
  custom domains are refused. The file must be a rosbag2 bag file in one of the uploader's
  [bag directories](#bag-directories): a regular file (after symbolic links and `..` are followed)
  inside one of them, named `.mcap` or `.db3`, optionally `.zstd`, that starts like one. A Command
  cannot upload, or with `delete_after_upload` delete, anything else on the robot. A request that
  breaks either rule fails with `INVALID_REQUEST`. Every `bag_path` that is refused, whether it is
  not there, outside the bag directories or not a bag, gets the same reason, `bag_path is not an
  allowed bag file`, so a Command cannot find out which other files the robot has; the bridge logs
  the actual reason on the robot.
- **Any bucket.** The bridge checks that the URL is an S3 one, not whose bucket it is: whoever may
  run the Command chooses where the bag goes, as with any presigned-URL upload. See
  [Who may control a robot from the cloud](security.md#who-may-control-a-robot-from-the-cloud).
- **Which file:** a snapshot closes the recorder's current bag and opens a new one; the uploader
  takes the closed file from the recorder's `events/write_split` event. That file must be in the
  bag directories too, so list the directory the recorder writes to (its `-o` parent).

## Bag directories

The uploader uploads only files in the directories that the `rosbag_uploader` section of the
[allowlists file](allowlists.md) (`allowlists_file:=` of the launch file) names:

```json
{
  "rosbag_uploader": {
    "bag_directories": ["/var/lib/robot/bags"]
  }
}
```

- Each entry is an absolute path. A file at any depth below one is in it, so a recorder started
  with `-o /var/lib/robot/bags/<run>` (rosbag2 makes that directory) writes into it.
- Directories are compared by their real paths, component by component: a symbolic link to a file
  outside is outside, and `/var/lib/robot/bags2` is not in `/var/lib/robot/bags`. A directory that
  does not exist yet matches nothing until it does.
- With no `rosbag_uploader` section, or no allowlists file, the uploader lists and uploads nothing:
  every operation fails with `INVALID_REQUEST` before the recorder is asked for a snapshot.
- The file is read when the bridge starts, so a new list applies when the bridge restarts; it
  cannot be changed from the cloud.
- Use directories that hold only bags: every bag file in them can be listed, uploaded and deleted
  by whoever may run the uploader's Commands. Running the bridge as a user that can read nothing
  else it does not need limits what it could read even then.

## Listing bags

`list` answers with the bag files in the bag directories, newest first, each with the path to give
`upload`:

```json
{
  "ros_service": "/aws_iot_bridge/rosbag_uploader/list",
  "request": {"max_bags": 20}
}
```

```json
{
  "bags": [
    {"bag_path": "/var/lib/robot/bags/run_3/run_3_0.mcap", "bytes": 52428800,
     "modified": "2026-11-19T14:15:51Z"}
  ],
  "truncated": false
}
```

- **What is listed:** every file at any depth below a bag directory that `upload` accepts, by the
  same rules (its name, how it starts, its real path inside a bag directory). The walk does not
  enter symbolic links to directories; a symbolic link to a file is listed if its target is an
  allowed bag. A file below two of the directories (one inside the other) is listed once. A
  directory that does not exist or cannot be read is skipped.
- **The fields:** `bag_path` is the path as found below the bag directory, as the allowlists file
  writes it, and `upload` accepts it; `bytes` is the size and `modified` the time of the last
  change, in UTC, to the second. The newest change comes first (ties by path).
- **`max_bags`** (optional, a positive integer) keeps only the newest that many.
- **`truncated`** is true when bags were left out: by `max_bags`, or because the directories hold
  more than 2000 bags. At 2000 the walk stops, so which bags are listed then depends on the order
  of the walk, not on their age, and the newest may be missing: narrow `bag_directories`, or move
  old bags off the robot (for example with `upload` and `delete_after_upload`).
- **Too large for the result:** an execution result holds at most 32768 bytes, which is about 300
  bags with paths of 40 characters, or 220 with paths of 80. A larger listing fails with
  `RESPONSE_TOO_LARGE`; ask for fewer with `max_bags`, or give `response_s3_presigned_url`, a
  presigned S3 PUT URL checked like `s3_presigned_url`. The listing is then uploaded there as JSON
  (`Content-Type: application/json`) and the result is `{"uploaded": true, "bytes": <size>}`; an
  upload that fails is `UPLOAD_FAILED`.
- **Off the executor:** the walk runs on a thread of its own, one listing at a time, in the order
  the Commands come, so a slow disk holds up neither the other nodes nor an upload, and a listing
  does not wait for an upload in progress.
- **A bag still being written** may be listed. A recorder's newest file is open until it is split
  or the recorder stops: a `.db3` being written passes every check, and an MCAP file holds only
  what the recorder has flushed so far (0 bytes at first, which is not listed, since it does not
  start like a bag). Look at `modified` and `bytes`: a bag whose time and size still change is
  still being written.

## Rolling buffer, not record-then-upload

The uploader pairs with a rosbag2 recorder running in snapshot mode (an always-on rolling buffer
in memory), so a snapshot captures the seconds *leading up to* an incident, not just the aftermath.

From rosbag2 0.33.1 (Lyrical; not Jazzy) the buffer can be bounded in time, and latched topics such
as `/tf_static`, which are published once at startup, can be written into every snapshot:

```
ros2 bag record --snapshot-mode --max-cache-size 0 --max-cache-duration 60 \
  --repeat-transient-local /tf_static --topics /odom /scan /tf /tf_static
```

On Jazzy the buffer is bounded in bytes only (`--max-cache-size`; size it from your topics' data
rate), and a latched topic rolls out of it soon after startup, so snapshots then have no static
transforms. Tools that only read the data (`ros2 bag info`, plots) do not need them; a 3D replay
does.

A recorder's other operations, `~/snapshot` (flush without uploading), `~/pause` and `~/resume`,
are **not** part of this node: they are the recorder's own ROS services, called through the
[services bridge](services-bridge.md) like any other once allowlisted
(`/rosbag2_recorder/snapshot` and so on). Pausing freezes the buffer, which preserves an incident
until someone uploads it, or stops recording where it is not allowed.

## Upload

A single HTTP PUT to the presigned S3 URL (at most 5 GB, no multipart, no credential provider): the
same mechanism works standalone and under Greengrass. The bag is streamed from disk (memory use
doesn't grow with its size) on a worker thread, one upload at a time, so an upload never holds up
the other nodes. A connection must be made within 30 s, and an upload that moves under 1 KiB/s for
60 s is abandoned; slow links are otherwise given as long as they need. `delete_after_upload`
removes the local bag on success.

Presigned URLs must be **SigV4** (the current AWS CLI/SDK default; older SDKs may default to SigV2,
which signs `Content-Type` and makes S3 reject the upload with 403).
