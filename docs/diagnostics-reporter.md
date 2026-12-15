# Diagnostics reporter

Node `/aws_iot_bridge/diagnostics_reporter` (component `aws_iot_bridge::DiagnosticsReporterNode`).

Surfaces robot health to the cloud by aggregating the ROS 2 `/diagnostics` topic
(`diagnostic_msgs/DiagnosticArray`) and reporting it to a
[named shadow](https://docs.aws.amazon.com/iot/latest/developerguide/iot-device-shadows.html)
called **`aws_iot_bridge_diagnostics`**, in its `reported` state. With
[fleet indexing](https://docs.aws.amazon.com/iot/latest/developerguide/iot-indexing.html) the fleet's
health becomes queryable ("which robots are in ERROR or WARN?"). It is change-driven, not
continuous: a report is published only when something in it has changed.

A typical exchange:

```mermaid
sequenceDiagram
    autonumber
    participant Op as Operator or<br/>application
    participant Sh as Diagnostics shadow<br/>+ fleet indexing
    participant DR as Diagnostics<br/>Reporter Node
    participant ROS as ROS 2 nodes<br/>(/diagnostics)

    loop Diagnostics published continuously
        ROS-->>DR: DiagnosticArray<br/>(no change: nothing reported)
    end
    ROS-->>DR: A component changes level
    DR->>Sh: Reported: new state/level
    Op->>Sh: Search for robots based<br/>on level or state
    Sh-->>Op: Matching robots
```

- **Aggregation:** keeps a per-component snapshot (latest `DiagnosticStatus` by name), collapsing
  the per-task array stream into one current view.
- **Change detection:** any difference between the report and the one last published is a change:
  a component appearing, or any of its fields (level, message, hardware ID, values). Reports are
  rate limited, not delayed: a change is published at once if enough time has passed since the last
  report, else when it has. That is 10 s if a component appeared or its level, message or hardware
  ID changed (including a transition to `STALE`, so "a component went silent" is surfaced), and 5
  minutes if only values changed (they are measurements, which may change at every message). The
  report is the state at that moment, so a change that is undone meanwhile is not published. The
  first report after start-up waits 10 s, to collect the components of the first messages.
- **Keeping `reported` true:** values that are no longer true are deleted from the shadow (reported
  as `null`), and components left from an earlier run are deleted before the first report: AWS may
  apply two updates in either order, so that report is sent only once AWS has accepted the delete
  (`update/accepted`).
- **Shadow document:** per-component state plus an `overall` rollup (worst of `ERROR` > `WARN` >
  `STALE` > `OK`) and a `summary` count by level, and the `values` of every component. A shadow
  document is limited to 8 KB by default (a limit AWS can raise for the account): a report over the
  limit is rejected and logged by the bridge, and the shadow then stops updating.
- **Zero-config:** no allowlist and no parameters: it reports everything it sees on
  `/diagnostics`.
- **Fleet indexing:** fleet indexing indexes only the named shadows you list
  ([managing thing indexing](https://docs.aws.amazon.com/iot/latest/developerguide/managing-index.html)):
  turn on named shadow indexing and add `aws_iot_bridge_diagnostics` to the indexing
  configuration's shadow names (fleet indexing is charged per indexed update and query). Then, for example, every robot reporting an error:
  `aws iot search-index --query-string 'shadow.name.aws_iot_bridge_diagnostics.reported.overall:ERROR'`.
  Query `overall` and `summary`: the component names under `components` come from the robot's
  diagnostics and often hold spaces and colons (`battery: Battery`).

Example `reported` state:

```json
{
  "overall": "WARN",
  "summary": {
    "OK": 1,
    "WARN": 1,
    "ERROR": 0,
    "STALE": 0
  },
  "components": {
    "battery: Battery": {
      "level": "WARN",
      "message": "below 30%",
      "hardware_id": "robot-1",
      "values": {
        "percentage": "28"
      }
    },
    "nav2: Controller": {
      "level": "OK",
      "message": "active",
      "hardware_id": "robot-1",
      "values": {
        "state": "ACTIVE"
      }
    }
  }
}
```
