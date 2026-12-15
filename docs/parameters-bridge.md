# Parameters bridge: ROS 2 parameters ↔ AWS IoT Device Shadows

Node `/aws_iot_bridge/parameters_bridge` (component `aws_iot_bridge::ParametersBridgeNode`).

Mirrors the parameters of ROS nodes to [named shadows](https://docs.aws.amazon.com/iot/latest/developerguide/iot-device-shadows.html)
of the [AWS IoT Device Shadow service](https://docs.aws.amazon.com/iot/latest/developerguide/iot-device-shadows.html),
one shadow per node. A shadow document has a `desired` section (what the cloud asks for) and a
`reported` section (what the robot confirms), and AWS calculates the `delta` between the two. The
cloud sets a parameter by writing the shadow's `desired` state; the bridge applies it to the node
and reports the node's actual values in `reported`. Changing a setting, such as a speed limit, on
one robot is one shadow update.

What it mirrors is its allowlist: the `parameters` section of the [allowlists file](allowlists.md),
read when the bridge starts.

A typical exchange:

```mermaid
sequenceDiagram
    autonumber
    participant Op as Operator or<br/>application
    participant Sh as Named shadow<br/>(one per node)
    participant PB as Parameters<br/>Bridge Node
    participant Node as ROS 2 node

    Op->>Sh: UpdateThingShadow:<br/>desired new value
    Sh-->>PB: Delta
    PB->>Node: set_parameters<br/>(converted to declared type)
    Node-->>PB: Accepted<br/>(or refused, with reason)
    PB->>Sh: Reported: new value<br/>(or refusal reason)
    Op->>Sh: GetThingShadow
    Sh-->>Op: Reported matches desired,<br/>delta cleared
```

## Allowlist

The nodes to mirror. Each node's parameters are mirrored to a named shadow; omit `parameters` to
mirror all of them:

```json
{
  "allowlist": [
    {
      "ros_node": "/controller_server"
    },
    {
      "ros_node": "/local_costmap/local_costmap",
      "parameters": [
        "inflation_layer.inflation_radius",
        "robot_radius"
      ]
    },
    {
      "ros_node": "/amcl"
    }
  ]
}
```

The shadow is named after the node, with the leading `/` dropped and the others replaced by `_`:
`/controller_server` → `controller_server`, `/local_costmap/local_costmap` →
`local_costmap_local_costmap`. Its keys are the parameters' names, exactly
(`FollowPath.vx_max`). AWS IoT allows shadow names of up to 64 characters: a node whose shadow name
would be longer is skipped, with a warning.

`ros_node` must be an absolute node name. A node in the bridge's own namespace (`/aws_iot_bridge/...`
by default), or a relative name, which resolves into it, is refused with a warning: the cloud must
not be able to reconfigure the bridge itself.

## Setting parameters from the cloud

A value set in a mirrored shadow's `desired` state is converted to the parameter's declared type
on the node: `1` is a valid value for a double parameter, and `3.0` for an integer one. A value
that does not fit (`1.5` for an integer, a string for a number) is not sent to the node; like a
value the node refuses, it is reported under `_status`, for example
`"_status": {"count": {"successful": false, "reason": "expected an integer, got 1.5"}}`. The other
parameters in the same update are still applied. `_status` holds only current failures: once the
parameter is set (a value that fits, or the node accepts it), its entry is removed.

While `desired` differs from `reported`, the shadow has a
[delta](https://docs.aws.amazon.com/iot/latest/developerguide/device-shadow-document.html), so a
value that could not be applied stays visible until it is.

For a double array parameter, write its whole numbers as doubles in `desired` (`[1.0, 2.0]`, not
`[1, 2]`). The value is applied either way, but the bridge reports `[1.0, 2.0]`, and the Device
Shadow service compares arrays element by element including number type (`[1]` differs from
`[1.0]`), so integers leave a delta that never clears. Single numbers compare by value, so `1` for
a double parameter is fine.

## Nodes that start, stop and restart

Each time an instance of a mirrored node starts (first start, restart, crash and restart), the
bridge fetches its shadow and syncs the node from it: the `desired` values that differ from the
node's are set, then all of the node's values are reported. A node that has no shadow yet gets one,
created from its values. A change written to the shadow while the node is not running is applied
when it starts.

## Changes made on the robot

Changes made on the robot (`ros2 param set`, another node, the node itself) are reported to
`reported` as they happen; a deleted parameter is reported as `null`. If the parameter has a value
in `desired`, the cloud wins: AWS sends a delta and the bridge sets the desired value again. A
parameter with no `desired` value just keeps the new value, and it stays until the node restarts
(then `desired` applies, as at any start). A node that keeps changing a parameter that `desired`
also sets makes the two fight; take such a parameter out of `desired`.

A node is detected through its `/parameter_events` publisher, which every rclpy node and every
rclcpp node with default options has. A node without one is not mirrored. rosbag2's recorder and
player (`ros2 bag record`, `ros2 bag play`) are such nodes: they only subscribe to
`/parameter_events`, so they cannot be mirrored.

A request to a mirrored node (listing, reading or setting its parameters) that gets no answer within
10 seconds is logged once as a warning, `<node>: no answer to <request> after 10 s`. The node may be
busy or gone, or something between the bridge and the node may be dropping the request: the
[access control](security.md#zenoh-rmw_zenoh) of some middleware does so without any error. The
bridge does nothing else about it.

## Shadow size

A shadow's state document is limited in size (8 KB by default; the quota can be raised, see
[AWS IoT Device Shadow quotas](https://docs.aws.amazon.com/general/latest/gr/iot-core.html)).
Mirroring all of a large node's parameters (Nav2's `controller_server`, for example) can go over
it. AWS then rejects the report (`413`, "The payload exceeds the maximum size allowed"), which the
bridge logs as `shadow '<name>' update rejected: ...`; `desired` values are still applied to the
node. List the parameters you need in the entry's `parameters` instead.

## Querying parameters across the fleet

With [fleet indexing](https://docs.aws.amazon.com/iot/latest/developerguide/iot-indexing.html), the
parameter shadows can be searched across the fleet, for example for every robot whose controller
runs at a given speed limit. Fleet indexing indexes only the named shadows you list
([managing thing indexing](https://docs.aws.amazon.com/iot/latest/developerguide/managing-index.html)):
turn on named shadow indexing and add each parameter shadow's name (`controller_server`, for
example) to the indexing configuration's shadow names, at most 10 by default (the quota can be
raised). Fleet indexing is charged for each indexed update and each query
([AWS IoT Device Management pricing](https://aws.amazon.com/iot-device-management/pricing/)).

Shadow keys are the parameters' names, dots included, and fleet indexing stores nested field names
with dots too, so a parameter is searched by its full name:

```
aws iot search-index --query-string 'shadow.name.controller_server.reported.FollowPath.vx_max:0.5'
```

Two consequences of the dots, from the fleet indexing documentation: a flat key such as
`FollowPath.vx_max` and a nested object `{"FollowPath": {"vx_max": ...}}` match the same query,
which is why AWS advises against periods in shadow field names (the bridge keeps the ROS names
exactly, so that each key is the parameter); and the name of a
[custom field](https://docs.aws.amazon.com/iot/latest/developerguide/managing-fleet-index.html)
used in aggregation queries may hold only letters, digits, `-` and `_` after its prefix, which a
parameter name with a dot does not meet. Search works for any parameter; statistics over the fleet
(aggregation) are for parameters whose names have no dots. Only values of simple types are indexed:
numbers, strings, booleans, and arrays of them.
