# DynaCharting manifest instruction catalogue

> **GENERATED — do not edit.** Produced from the engine's instruction registry by
> `bash scripts/gen-manifest-catalogue.sh` (ENC-1692). `ctest -R dc_enc1692_catalogue`
> fails when this file or `catalogue.json` differs from what the registry emits.

- Language: `dc-manifest/1`
- Catalogue format: `dc-manifest-catalogue/1`
- Fingerprint: `fnv1a64:a1c166246926f3f7`
- 36 instructions in 12 sections

The instruction set is the source of truth for what the engine accepts (manifest-view-plan SPEC D8). `Manifest::load` and `ManifestValidator` both dispatch every node through it: an instruction, a major or a param that is not listed here is an error, never ignored.

**Scope.** The params schemas are exactly what the engine's generic param check enforces. Not expressed here: rules a unit checks in its own apply step (e.g. scale domain/range consistency, column dtypes against a mark's pipeline), and the front-end's walk rules (id/version are strings, version equals `language`, ids unique within a list section, `@major` syntax, a dotted type must carry its section's prefix). A manifest that passes this schema can still fail Manifest::load / ManifestValidator; their verdict is authoritative.

A node names its instruction with its section's type key. Inside a section a bare type is prefixed with the section's prefix (`"linear"` in `scales` is `scale.linear`), and a type with no `@major` means major 1. A node with no type uses the section's default type.

## Sections

Applied in this order. A top-level key that is not a section, `id` or `version` is an error.

| key | shape | category | prefix | type key | default type | required | doc |
|---|---|---|---|---|---|---|---|
| `data.sources` | list | data | `source` | `type` | `columns` | yes, non-empty | Data sources: each declares a table of typed columns. |
| `transforms` | list | data | `transform` | `op` |  |  | Transforms (optional): each derives a dataset from a source or another transform; marks and scales name it like a source. |
| `coords` | single | layout | `coords` | `type` | `cartesian` |  | The coordinate system (optional). |
| `layout` | single | layout | `layout` | `type` |  |  | The pane layout box (optional): the pane's rect, its plot box and the gutters other instructions reserve. Absent: marks fill the whole canvas. |
| `scales` | list | scale | `scale` | `type` |  | yes, non-empty | Scales: each maps a data domain onto a range. |
| `marks` | list | mark | `mark` | `type` |  | yes, non-empty | Marks: each encodes a source's rows onto a pipeline. |
| `fit` | list | fit | `fit` | `type` |  |  | Fit (required for every continuous Y scale): each node gives one scale its domain policy, or modifies it. Exactly one policy per Y scale; no default. |
| `follow` | single | follow | `follow` | `type` |  |  | Follow (required when a source is live): how the view's X window tracks a growing stream. One policy; no default. |
| `axes` | list | guide | `axis` | `type` |  |  | Axes (optional, D6): each reserves a gutter band in the pane's layout box and draws a spine, ticks, labels and an optional title there. No axes: zero gutters, and the plot box is the pane. |
| `discover` | list | discover | `discover` | `type` |  |  | Discover (optional): per stream source, what the view does about undiscovered space. Without it the view stays inside the rows held. Needs the stream's schema to carry a time basis (x is a bar ordinal); a KEYED source is discovered along the key its marks place x by, which must be ordered and held as its compact step count. |
| `font` | single | resource | `font` | `type` |  |  | The font (optional): the one font the manifest's text — axis tick labels and titles — is drawn with. The host resolves it and loads it into the engine's glyph atlas. A manifest with axes and no font loads, draws no text, and is warned (NoFont). |
| `play` | single | play | `play` | `type` |  |  | Play (optional): the view draws one frame at a time along a declared key of a KEYED stream (time, bucketed at the frame rate). Absent: every row held is drawn. |

## Instructions

| instruction | category |
|---|---|
| [`axis.x@1`](#axis.x@1) | guide |
| [`axis.y@1`](#axis.y@1) | guide |
| [`coords.cartesian@1`](#coords.cartesian@1) | layout |
| [`discover.bound@1`](#discover.bound@1) | discover |
| [`discover.onEnter@1`](#discover.onEnter@1) | discover |
| [`discover.start@1`](#discover.start@1) | discover |
| [`fit.fixed@1`](#fit.fixed@1) | fit |
| [`fit.includeZero@1`](#fit.includeZero@1) | fit |
| [`fit.lifetime@1`](#fit.lifetime@1) | fit |
| [`fit.visibleX@1`](#fit.visibleX@1) | fit |
| [`follow.holdOnPan@1`](#follow.holdOnPan@1) | follow |
| [`follow.live@1`](#follow.live@1) | follow |
| [`font.resource@1`](#font.resource@1) | resource |
| [`layout.pane@1`](#layout.pane@1) | layout |
| [`mark.candle@1`](#mark.candle@1) | mark |
| [`mark.line@1`](#mark.line@1) | mark |
| [`mark.point@1`](#mark.point@1) | mark |
| [`mark.rect@1`](#mark.rect@1) | mark |
| [`play.frames@1`](#play.frames@1) | play |
| [`scale.band@1`](#scale.band@1) | scale |
| [`scale.linear@1`](#scale.linear@1) | scale |
| [`scale.point@1`](#scale.point@1) | scale |
| [`scale.time@1`](#scale.time@1) | scale |
| [`source.columns@1`](#source.columns@1) | data |
| [`source.stream@1`](#source.stream@1) | data |
| [`transform.aggregate@1`](#transform.aggregate@1) | data |
| [`transform.bin@1`](#transform.bin@1) | data |
| [`transform.customCompute@1`](#transform.customCompute@1) | data |
| [`transform.filter@1`](#transform.filter@1) | data |
| [`transform.formula@1`](#transform.formula@1) | data |
| [`transform.join@1`](#transform.join@1) | data |
| [`transform.lookup@1`](#transform.lookup@1) | data |
| [`transform.sample@1`](#transform.sample@1) | data |
| [`transform.sort@1`](#transform.sort@1) | data |
| [`transform.stack@1`](#transform.stack@1) | data |
| [`transform.window@1`](#transform.window@1) | data |

<a id="axis.x@1"></a>
### `axis.x@1`

Category: **guide**

An optional horizontal axis for one X scale: a spine along the plot box's bottom (or top) edge, a tick and label per nice value of the visible domain, and an optional title under the labels. It reserves its gutter in the pane's layout box, so it needs layout.pane@1. scale.time gives time ticks labelled in the ISO grammar (date-time when the view crosses a UTC day); scale.linear gives numeric ticks. Labels that would overlap are thinned. Sizes are layout px and scale with the pixel ratio.

| param | type | required | constraints | doc |
|---|---|---|---|---|
| `id` | string |  | non-empty | Optional node id. |
| `scale` | string | yes | non-empty | The X scale (scale.linear or scale.time) it labels: one some mark binds on x / x2. scale.time gives time ticks. |
| `side` | string |  | one of `bottom`, `top` | `bottom` (default) or `top`. |
| `title` | string |  | non-empty | Axis title, printable ASCII, centred under (or over) the labels. |
| `size` | number |  | in [1, 2000] | Gutter height for ticks + labels, layout px. Default tick + one label line (19 at fontPx 11). A title adds its own line. |
| `fontPx` | number |  | in [4, 200] | Label and title height, layout px. Default 11. |
| `ticks` | number |  | integer; in [1, 50] | Target tick count (a hint; ticks land on nice values). Default 5. |
| `tickColor` | string |  |  | Spine + tick colour, "#rrggbb[aa]". |
| `labelColor` | string |  |  | Label + title colour, "#rrggbb[aa]". |

References:

- `scale` names a **scale** entry

Example:

```json
{
  "version": "dc-manifest/1",
  "id": "ex-axis-x",
  "data": {
    "sources": [{
        "id": "d",
        "columns": {
          "t": {
            "dtype": "timestamp"
          },
          "y": {
            "dtype": "f32"
          }
        }
      }]
  },
  "layout": {
    "type": "pane"
  },
  "scales": [{
      "id": "xt",
      "type": "time",
      "domainFrom": {
        "data": "d",
        "field": "t"
      },
      "range": [-1, 1]
    }, {
      "id": "sy",
      "type": "linear",
      "range": [-1, 1]
    }],
  "marks": [{
      "id": "l",
      "type": "line",
      "from": "d",
      "encoding": {
        "x": {
          "scale": "xt",
          "field": "t"
        },
        "y": {
          "scale": "sy",
          "field": "y"
        }
      }
    }],
  "fit": [{
      "type": "lifetime",
      "scale": "sy"
    }],
  "axes": [{
      "type": "x",
      "scale": "xt",
      "title": "Time (UTC)"
    }]
}
```

<a id="axis.y@1"></a>
### `axis.y@1`

Category: **guide**

An optional vertical axis for one Y scale: a spine along the plot box's left (or right) edge, a tick and label per nice value of the domain the plot box shows (through the scale and its fit, so it follows the fit), and an optional title. It reserves its gutter in the pane's layout box, so it needs layout.pane@1; with no axis the gutter is zero. Numeric ticks for scale.linear, time ticks for scale.time (the scale type decides; a column's `role` is not read). Sizes are layout px and scale with the pixel ratio.

| param | type | required | constraints | doc |
|---|---|---|---|---|
| `id` | string |  | non-empty | Optional node id. |
| `scale` | string | yes | non-empty | The Y scale (scale.linear or scale.time) it labels: one some mark binds on a y channel. A fitted scale's axis follows its fit. |
| `side` | string |  | one of `left`, `right` | `left` (default) or `right`. |
| `title` | string |  | non-empty | Axis title, printable ASCII. Drawn horizontally in its own band of the TOP gutter, over the axis (text is never rotated). |
| `size` | number |  | in [1, 2000] | Gutter width for ticks + labels, layout px. Default 64; a label wider than this is not drawn and is reported. |
| `fontPx` | number |  | in [4, 200] | Label and title height, layout px. Default 11. |
| `ticks` | number |  | integer; in [1, 50] | Target tick count (a hint; ticks land on nice values). Default 5. |
| `tickColor` | string |  |  | Spine + tick colour, "#rrggbb[aa]". |
| `labelColor` | string |  |  | Label + title colour, "#rrggbb[aa]". |
| `titleInset` | number |  | in [0, 2000] | Distance from the title to the outer edge of this axis's band (the pane edge for the outermost axis), layout px, measured along the axis's side: from the left edge for `left`, the right edge for `right`. Default 3. Moves only the title; the gutters and the plot box are unchanged. The title is still kept inside the pane. |

References:

- `scale` names a **scale** entry

Example:

```json
{
  "version": "dc-manifest/1",
  "id": "ex-axis-y",
  "data": {
    "sources": [{
        "id": "d",
        "columns": {
          "x": {
            "dtype": "f32"
          },
          "y": {
            "dtype": "f32"
          }
        }
      }]
  },
  "layout": {
    "type": "pane"
  },
  "scales": [{
      "id": "sx",
      "type": "linear",
      "domain": [0, 1],
      "range": [-1, 1]
    }, {
      "id": "sy",
      "type": "linear",
      "range": [-1, 1]
    }],
  "marks": [{
      "id": "p",
      "type": "point",
      "from": "d",
      "encoding": {
        "x": {
          "scale": "sx",
          "field": "x"
        },
        "y": {
          "scale": "sy",
          "field": "y"
        }
      }
    }],
  "fit": [{
      "type": "lifetime",
      "scale": "sy"
    }],
  "axes": [{
      "type": "y",
      "scale": "sy",
      "title": "Price"
    }]
}
```

<a id="coords.cartesian@1"></a>
### `coords.cartesian@1`

Category: **layout**

Cartesian coordinates: x and y scales map independently onto the pane. The `coords` section is optional and this is the system a manifest without one is drawn in.

Params: none (besides its type).

Example:

```json
{
  "version": "dc-manifest/1",
  "id": "ex-coords-cartesian",
  "data": {
    "sources": [{
        "id": "d",
        "columns": {
          "x": {
            "dtype": "f32"
          },
          "y": {
            "dtype": "f32"
          }
        }
      }]
  },
  "coords": {
    "type": "cartesian"
  },
  "scales": [{
      "id": "s",
      "type": "linear",
      "domain": [0, 1],
      "range": "width"
    }],
  "marks": [{
      "id": "p",
      "type": "point",
      "from": "d",
      "encoding": {
        "x": {
          "field": "x"
        },
        "y": {
          "field": "y"
        }
      }
    }]
}
```

<a id="discover.bound@1"></a>
### `discover.bound@1`

Category: **discover**

Bound the source's discovered space to `extent` bars around the view: centred on it, but never past the newest discovered bar, and never smaller than the view. Once rows or discovered space overrun the bound by a quarter of `extent`, everything outside it is evicted, so between `extent` and 1.25 x `extent` bars stay discovered and an eviction runs about once per `extent`/4 new bars. The view's own window is never evicted. Requires discover.onEnter@1 on the same source, so evicted space is rediscovered when the view returns to it. With follow.live@1 this keeps the newest bars and drops the oldest: a sliding window, with no window feature.

| param | type | required | constraints | doc |
|---|---|---|---|---|
| `source` | string | yes | non-empty | The source.stream@1 source whose X space this governs (its `id`). Its stream's schema must carry a time basis, or, for a KEYED stream, a compact form for the key the marks place x by. |
| `extent` | number | yes | integer; in [1, 1000000000] | How many bars (x ordinals) stay discovered: the bound is `extent` bars centred on the view's X window, widened to cover the window when the window is wider, and never reaching past the newest discovered bar. |

References:

- `source` names a **data** entry

Example:

```json
{
  "version": "dc-manifest/1",
  "id": "ex-discover-bound",
  "data": {
    "sources": [{
        "id": "bars",
        "type": "stream",
        "stream": "bars",
        "fields": ["o", "h", "l", "c"],
        "consume": "latestPerBucket"
      }]
  },
  "scales": [{
      "id": "sx",
      "type": "linear",
      "domain": [0, 100],
      "range": "width"
    }, {
      "id": "sy",
      "type": "linear",
      "range": "height"
    }],
  "marks": [{
      "id": "candles",
      "type": "candle",
      "from": "bars",
      "pipeline": "instancedCandle@1",
      "encoding": {
        "x": {
          "scale": "sx",
          "field": "x"
        },
        "yOpen": {
          "scale": "sy",
          "field": "o"
        },
        "yClose": {
          "scale": "sy",
          "field": "c"
        },
        "yHigh": {
          "scale": "sy",
          "field": "h"
        },
        "yLow": {
          "scale": "sy",
          "field": "l"
        },
        "width": {
          "value": 0.4
        }
      }
    }],
  "fit": [{
      "type": "fit.visibleX@1",
      "scale": "sy"
    }],
  "follow": {
    "type": "follow.live@1"
  },
  "discover": [{
      "type": "discover.onEnter@1",
      "source": "bars"
    }, {
      "type": "discover.bound@1",
      "source": "bars",
      "extent": 500
    }]
}
```

<a id="discover.onEnter@1"></a>
### `discover.onEnter@1`

Category: **discover**

Let the view enter the source's undiscovered space, and rediscover it: whenever the view's X window (after a pan, a zoom, or a follow) covers bar ordinals the source has not discovered, the engine queues one region request {source, stream, x0, x1} per uncovered interval, in whole bars, for the host to take (takeRegionRequests) and answer (ingestRegion). A request in flight is not repeated; a reply retires every request it overlaps, so what it did not cover is asked for again. Space answered with no records is discovered-and-empty. Nothing is asked before the source has discovered anything. Under a follow policy the view pins to the newest live bar seen. Without this unit a pan only moves over the rows held. On a KEYED source the bars are the compact steps of the key the marks place x by, and each request also carries `ranges`: that key's range, inclusive, in its own units; every other key is left out, which asks for all of it. Such a request is answered with ingestRegionRanges.

| param | type | required | constraints | doc |
|---|---|---|---|---|
| `source` | string | yes | non-empty | The source.stream@1 source whose X space this governs (its `id`). Its stream's schema must carry a time basis, or, for a KEYED stream, a compact form for the key the marks place x by. |

References:

- `source` names a **data** entry

Example:

```json
{
  "version": "dc-manifest/1",
  "id": "ex-discover-onenter",
  "data": {
    "sources": [{
        "id": "bars",
        "type": "stream",
        "stream": "bars",
        "fields": ["o", "h", "l", "c"],
        "consume": "latestPerBucket"
      }]
  },
  "scales": [{
      "id": "sx",
      "type": "linear",
      "domain": [0, 100],
      "range": "width"
    }, {
      "id": "sy",
      "type": "linear",
      "range": "height"
    }],
  "marks": [{
      "id": "candles",
      "type": "candle",
      "from": "bars",
      "pipeline": "instancedCandle@1",
      "encoding": {
        "x": {
          "scale": "sx",
          "field": "x"
        },
        "yOpen": {
          "scale": "sy",
          "field": "o"
        },
        "yClose": {
          "scale": "sy",
          "field": "c"
        },
        "yHigh": {
          "scale": "sy",
          "field": "h"
        },
        "yLow": {
          "scale": "sy",
          "field": "l"
        },
        "width": {
          "value": 0.4
        }
      }
    }],
  "fit": [{
      "type": "fit.visibleX@1",
      "scale": "sy"
    }],
  "follow": {
    "type": "follow.live@1"
  },
  "discover": [{
      "type": "discover.onEnter@1",
      "source": "bars"
    }]
}
```

<a id="discover.start@1"></a>
### `discover.start@1`

Category: **discover**

Declare where the source's space starts: as soon as the stream's schema is known — at load, before any data — the engine queues region requests {source, stream, x0, x1} for the bars (on a KEYED source, the steps of the key its marks place x by) whose values lie in [lo, hi], less any space already discovered or in flight, for the host to take (takeRegionRequests) and answer (ingestRegion; on a KEYED source each request also carries `ranges` and is answered with ingestRegionRanges). The range is asked once per manifest load: what a reply does not cover is not asked again by this unit (discover.onEnter@1 asks for what the view enters). It does not move the view: what the view shows is the X scale's, the fit's and the follow's. lo and hi are data values, never a time relative to now.

| param | type | required | constraints | doc |
|---|---|---|---|---|
| `source` | string | yes | non-empty | The source.stream@1 source whose X space this governs (its `id`). Its stream's schema must carry a time basis, or, for a KEYED stream, a compact form for the key the marks place x by. |
| `lo` | string \| number | yes |  | The first value of the starting range, inclusive, in the units of the axis the source is discovered along: a bar ordinal on the [x][fields] layout; on a KEYED source, a value of the key its marks place x by. An INT64 key's value is an integer literal or a decimal string, both exact. |
| `hi` | string \| number | yes |  | The last value of the starting range, inclusive, in the same units as `lo`. |

References:

- `source` names a **data** entry

Example:

```json
{
  "version": "dc-manifest/1",
  "id": "ex-discover-start",
  "data": {
    "sources": [{
        "id": "bars",
        "type": "stream",
        "stream": "bars",
        "fields": ["o", "h", "l", "c"],
        "consume": "latestPerBucket"
      }]
  },
  "scales": [{
      "id": "sx",
      "type": "linear",
      "domain": [0, 100],
      "range": "width"
    }, {
      "id": "sy",
      "type": "linear",
      "range": "height"
    }],
  "marks": [{
      "id": "candles",
      "type": "candle",
      "from": "bars",
      "pipeline": "instancedCandle@1",
      "encoding": {
        "x": {
          "scale": "sx",
          "field": "x"
        },
        "yOpen": {
          "scale": "sy",
          "field": "o"
        },
        "yClose": {
          "scale": "sy",
          "field": "c"
        },
        "yHigh": {
          "scale": "sy",
          "field": "h"
        },
        "yLow": {
          "scale": "sy",
          "field": "l"
        },
        "width": {
          "value": 0.4
        }
      }
    }],
  "fit": [{
      "type": "fit.visibleX@1",
      "scale": "sy"
    }],
  "follow": {
    "type": "follow.live@1"
  },
  "discover": [{
      "type": "discover.start@1",
      "source": "bars",
      "lo": 0,
      "hi": 99
    }, {
      "type": "discover.onEnter@1",
      "source": "bars"
    }]
}
```

<a id="fit.fixed@1"></a>
### `fit.fixed@1`

Category: **fit**

Fix a Y scale's domain to explicit [min, max] bounds. The data is never read: values outside the bounds draw outside the plot.

| param | type | required | constraints | doc |
|---|---|---|---|---|
| `scale` | string | yes | non-empty | The continuous (scale.linear) Y scale this fit applies to. |
| `min` | number | yes |  | The lower bound of the Y domain. |
| `max` | number | yes |  | The upper bound of the Y domain; must be greater than `min`. |

References:

- `scale` names a **scale** entry

Example:

```json
{
  "version": "dc-manifest/1",
  "id": "ex-fit-fixed",
  "data": {
    "sources": [{
        "id": "d",
        "columns": {
          "x": {
            "dtype": "f32"
          },
          "y": {
            "dtype": "f32"
          }
        }
      }]
  },
  "scales": [{
      "id": "sx",
      "type": "linear",
      "domainFrom": {
        "data": "d",
        "field": "x"
      },
      "range": "width"
    }, {
      "id": "sy",
      "type": "linear",
      "range": "height"
    }],
  "marks": [{
      "id": "p",
      "type": "point",
      "from": "d",
      "encoding": {
        "x": {
          "scale": "sx",
          "field": "x"
        },
        "y": {
          "scale": "sy",
          "field": "y"
        }
      }
    }],
  "fit": [{
      "type": "fit.fixed@1",
      "scale": "sy",
      "min": 0,
      "max": 100
    }]
}
```

<a id="fit.includeZero@1"></a>
### `fit.includeZero@1`

Category: **fit** (modifier: composes with a policy, never satisfies the requirement alone)

Modifier: widen the Y domain the scale's fit policy produced so it contains 0 (e.g. volume bars measured from zero). It needs a policy on the same scale and never satisfies the fit requirement on its own.

| param | type | required | constraints | doc |
|---|---|---|---|---|
| `scale` | string | yes | non-empty | The continuous (scale.linear) Y scale this fit applies to. |

References:

- `scale` names a **scale** entry

Example:

```json
{
  "version": "dc-manifest/1",
  "id": "ex-fit-includezero",
  "data": {
    "sources": [{
        "id": "d",
        "columns": {
          "x": {
            "dtype": "f32"
          },
          "v": {
            "dtype": "f32"
          }
        }
      }]
  },
  "scales": [{
      "id": "sx",
      "type": "linear",
      "domainFrom": {
        "data": "d",
        "field": "x"
      },
      "range": "width"
    }, {
      "id": "sv",
      "type": "linear",
      "range": "height"
    }],
  "marks": [{
      "id": "p",
      "type": "point",
      "from": "d",
      "encoding": {
        "x": {
          "scale": "sx",
          "field": "x"
        },
        "y": {
          "scale": "sv",
          "field": "v"
        }
      }
    }],
  "fit": [{
      "type": "fit.lifetime@1",
      "scale": "sv"
    }, {
      "type": "fit.includeZero@1",
      "scale": "sv"
    }]
}
```

<a id="fit.lifetime@1"></a>
### `fit.lifetime@1`

Category: **fit**

Fit a Y scale to every row seen so far: the running [min, max] of every y field the scale places, folded in O(new rows). Extremes stay in the domain after they scroll out of view. 'Lifetime' is the discovered extent: rows the engine no longer holds are not remembered.

| param | type | required | constraints | doc |
|---|---|---|---|---|
| `scale` | string | yes | non-empty | The continuous (scale.linear) Y scale this fit applies to. |

References:

- `scale` names a **scale** entry

Example:

```json
{
  "version": "dc-manifest/1",
  "id": "ex-fit-lifetime",
  "data": {
    "sources": [{
        "id": "d",
        "columns": {
          "x": {
            "dtype": "f32"
          },
          "y": {
            "dtype": "f32"
          }
        }
      }]
  },
  "scales": [{
      "id": "sx",
      "type": "linear",
      "domainFrom": {
        "data": "d",
        "field": "x"
      },
      "range": "width"
    }, {
      "id": "sy",
      "type": "linear",
      "range": "height"
    }],
  "marks": [{
      "id": "l",
      "type": "line",
      "from": "d",
      "encoding": {
        "x": {
          "scale": "sx",
          "field": "x"
        },
        "y": {
          "scale": "sy",
          "field": "y"
        }
      }
    }],
  "fit": [{
      "type": "fit.lifetime@1",
      "scale": "sy"
    }]
}
```

<a id="fit.visibleX@1"></a>
### `fit.visibleX@1`

Category: **fit**

Fit a Y scale to the data inside the visible X window: the [min, max] of every y field the scale places, over the rows whose x lies in the window. Extremes outside the window are ignored. The window is the view's (the x scale's domain until the view sets one); with an empty window the last fit is held.

| param | type | required | constraints | doc |
|---|---|---|---|---|
| `scale` | string | yes | non-empty | The continuous (scale.linear) Y scale this fit applies to. |

References:

- `scale` names a **scale** entry

Example:

```json
{
  "version": "dc-manifest/1",
  "id": "ex-fit-visiblex",
  "data": {
    "sources": [{
        "id": "d",
        "columns": {
          "x": {
            "dtype": "f32"
          },
          "y": {
            "dtype": "f32"
          }
        }
      }]
  },
  "scales": [{
      "id": "sx",
      "type": "linear",
      "domain": [0, 100],
      "range": "width"
    }, {
      "id": "sy",
      "type": "linear",
      "range": "height"
    }],
  "marks": [{
      "id": "p",
      "type": "point",
      "from": "d",
      "encoding": {
        "x": {
          "scale": "sx",
          "field": "x"
        },
        "y": {
          "scale": "sy",
          "field": "y"
        }
      }
    }],
  "fit": [{
      "type": "fit.visibleX@1",
      "scale": "sy"
    }]
}
```

<a id="follow.holdOnPan@1"></a>
### `follow.holdOnPan@1`

Category: **follow**

Follow the newest row like follow.live@1 until the user pans. A pan stops following: the window is held where the pan left it, and appends do not move it, until an explicit viewport reset resumes following. A zoom does not stop following. Moving the window writes a transform, never a vertex byte.

Params: none (besides its type).

Example:

```json
{
  "version": "dc-manifest/1",
  "id": "ex-follow-holdonpan",
  "data": {
    "sources": [{
        "id": "d",
        "columns": {
          "x": {
            "dtype": "f32"
          },
          "y": {
            "dtype": "f32"
          }
        }
      }]
  },
  "scales": [{
      "id": "sx",
      "type": "linear",
      "domain": [0, 100],
      "range": "width"
    }, {
      "id": "sy",
      "type": "linear",
      "range": "height"
    }],
  "marks": [{
      "id": "p",
      "type": "point",
      "from": "d",
      "encoding": {
        "x": {
          "scale": "sx",
          "field": "x"
        },
        "y": {
          "scale": "sy",
          "field": "y"
        }
      }
    }],
  "fit": [{
      "type": "fit.visibleX@1",
      "scale": "sy"
    }],
  "follow": {
    "type": "follow.holdOnPan@1"
  }
}
```

<a id="follow.live@1"></a>
### `follow.live@1`

Category: **follow**

Keep the view's X window pinned to the newest row: its right edge is the largest x discovered, and its width is the X scale's domain span until a zoom changes it. A pan moves the view over discovered space; the next append re-pins it to the newest row. A reset re-pins it at the domain span. Moving the window writes a transform, never a vertex byte.

Params: none (besides its type).

Example:

```json
{
  "version": "dc-manifest/1",
  "id": "ex-follow-live",
  "data": {
    "sources": [{
        "id": "d",
        "columns": {
          "x": {
            "dtype": "f32"
          },
          "y": {
            "dtype": "f32"
          }
        }
      }]
  },
  "scales": [{
      "id": "sx",
      "type": "linear",
      "domain": [0, 100],
      "range": "width"
    }, {
      "id": "sy",
      "type": "linear",
      "range": "height"
    }],
  "marks": [{
      "id": "p",
      "type": "point",
      "from": "d",
      "encoding": {
        "x": {
          "scale": "sx",
          "field": "x"
        },
        "y": {
          "scale": "sy",
          "field": "y"
        }
      }
    }],
  "fit": [{
      "type": "fit.visibleX@1",
      "scale": "sy"
    }],
  "follow": {
    "type": "follow.live@1"
  }
}
```

<a id="font.resource@1"></a>
### `font.resource@1`

Category: **resource**

The font the manifest's text is drawn with: axis tick labels and titles. The engine records the reference and never fetches it; the host resolves `src` to font bytes and loads them through the engine's own text system (stb_truetype glyph atlas, SDF text). Until the font arrives, axes draw their spines and ticks and guideWarnings() says the text is waiting on this font. One font per manifest, in the host's one glyph atlas: a single TTF/OTF face (not a collection), and glyphs the atlas already rasterised from an earlier, different font are not redrawn (LIMITATIONS.md DC-L-1796). Serve fonts you trust: the text system is not a hardened font parser.

| param | type | required | constraints | doc |
|---|---|---|---|---|
| `src` | string | yes | non-empty | The font, as a reference the host resolves to TTF/OTF bytes. @repo/dc-wasm's EngineHost fetches it as a URL (absolute, or relative to the page) unless the host supplies resolveFont. Printable ASCII, at most 2048 bytes. |

Example:

```json
{
  "version": "dc-manifest/1",
  "id": "ex-font-resource",
  "data": {
    "sources": [{
        "id": "d",
        "columns": {
          "x": {
            "dtype": "f32"
          },
          "y": {
            "dtype": "f32"
          }
        }
      }]
  },
  "layout": {
    "type": "pane"
  },
  "font": {
    "type": "resource",
    "src": "fonts/FiraSans-Regular.ttf"
  },
  "scales": [{
      "id": "sx",
      "type": "linear",
      "domain": [0, 10],
      "range": [-1, 1]
    }, {
      "id": "sy",
      "type": "linear",
      "range": [-1, 1]
    }],
  "marks": [{
      "id": "p",
      "type": "point",
      "from": "d",
      "encoding": {
        "x": {
          "scale": "sx",
          "field": "x"
        },
        "y": {
          "scale": "sy",
          "field": "y"
        }
      }
    }],
  "fit": [{
      "type": "fixed",
      "scale": "sy",
      "min": 0,
      "max": 1
    }],
  "axes": [{
      "type": "axis.x@1",
      "scale": "sx"
    }]
}
```

<a id="layout.pane@1"></a>
### `layout.pane@1`

Category: **layout**

A pane layout box: the pane's rect in the canvas, its plot box, and four named gutters (left, right, top, bottom). Marks are mapped into the plot box: a scale range is in pane-local clip units ([-1, 1] spans the pane), and the plot box is the pane minus whatever other instructions (axes, later legends) reserve in its gutters, in surface pixels. Nothing reserves by default, so with no reservation the plot box is the pane; no axes is a zero gutter. A manifest with no `layout` section draws into the whole canvas exactly as before.

| param | type | required | constraints | doc |
|---|---|---|---|---|
| `region` | object |  |  | The pane's rect in the canvas, in clip units (y up, each edge in [-1, 1]). Omitted: the whole canvas. |
| `region.clipXMin` | number | yes |  | Left edge. |
| `region.clipXMax` | number | yes |  | Right edge (> clipXMin). |
| `region.clipYMin` | number | yes |  | Bottom edge. |
| `region.clipYMax` | number | yes |  | Top edge (> clipYMin). |

Example:

```json
{
  "version": "dc-manifest/1",
  "id": "ex-layout-pane",
  "data": {
    "sources": [{
        "id": "d",
        "columns": {
          "x": {
            "dtype": "f32"
          },
          "y": {
            "dtype": "f32"
          }
        }
      }]
  },
  "layout": {
    "type": "pane",
    "region": {
      "clipXMin": -1,
      "clipXMax": 1,
      "clipYMin": -1,
      "clipYMax": 1
    }
  },
  "scales": [{
      "id": "sx",
      "type": "linear",
      "domain": [0, 1],
      "range": [-1, 1]
    }, {
      "id": "sy",
      "type": "linear",
      "range": [-1, 1]
    }],
  "marks": [{
      "id": "p",
      "type": "point",
      "from": "d",
      "encoding": {
        "x": {
          "scale": "sx",
          "field": "x"
        },
        "y": {
          "scale": "sy",
          "field": "y"
        }
      }
    }],
  "fit": [{
      "type": "fixed",
      "scale": "sy",
      "min": 0,
      "max": 1
    }]
}
```

<a id="mark.candle@1"></a>
### `mark.candle@1`

Category: **mark**

One OHLC candle per row on instancedCandle@1: `x`, `yOpen`, `yHigh`, `yLow`, `yClose` (aliases open/high/low/close) and a half-width `width`. `color` may carry a `condition` whose value is the up colour, its own `value` being the down colour.

| param | type | required | constraints | doc |
|---|---|---|---|---|
| `id` | string | yes | non-empty | The mark id. |
| `from` | string | yes | non-empty | The source id the mark draws from. |
| `pipeline` | string |  |  | Optional pin of the mark's pipeline; must be the mark's own (a line may pin `line2d@1` to opt out of `lineAA@1`). |
| `encoding` | object | yes | keys: `x`, `y`, `x2`, `y2`, `yOpen`, `open`, `yHigh`, `high`, `yLow`, `low`, `yClose`, `close`, `width`, `size`, `color` | Channel -> binding. The key set is closed; an unknown key is an error. |
| `encoding.*` | object |  |  | A channel binding: { scale?, field } \| { value } ; for `color`: { value: "#rrggbb" } or, on a candle, { condition: { value: up }, value: down }. |
| `encoding.*.field` | string |  |  | A column of the mark's source. |
| `encoding.*.scale` | string |  |  | A scale id; omitted => identity. |
| `encoding.*.value` | string \| number |  |  | A constant: a number for a position/size channel, a hex string for `color`. |
| `encoding.*.condition` | object |  |  | `color` only: the up colour of a candle. |
| `encoding.*.condition.value` | string | yes |  | Hex colour. |

References:

- `from` names a **data** entry
- `encoding.*.scale` names a **scale** entry

Example:

```json
{
  "version": "dc-manifest/1",
  "id": "ex-mark-candle",
  "data": {
    "sources": [{
        "id": "d",
        "columns": {
          "t": {
            "dtype": "f32"
          },
          "o": {
            "dtype": "f32"
          },
          "h": {
            "dtype": "f32"
          },
          "l": {
            "dtype": "f32"
          },
          "c": {
            "dtype": "f32"
          }
        }
      }]
  },
  "scales": [{
      "id": "yp",
      "type": "linear",
      "range": "height"
    }],
  "marks": [{
      "id": "k",
      "type": "candle",
      "from": "d",
      "encoding": {
        "x": {
          "field": "t"
        },
        "yOpen": {
          "scale": "yp",
          "field": "o"
        },
        "yHigh": {
          "scale": "yp",
          "field": "h"
        },
        "yLow": {
          "scale": "yp",
          "field": "l"
        },
        "yClose": {
          "scale": "yp",
          "field": "c"
        },
        "width": {
          "value": 0.4
        },
        "color": {
          "condition": {
            "value": "#26a69a"
          },
          "value": "#ef5350"
        }
      }
    }],
  "fit": [{
      "type": "lifetime",
      "scale": "yp"
    }]
}
```

<a id="mark.line@1"></a>
### `mark.line@1`

Category: **mark**

A polyline through the source's rows in order. Draws on lineAA@1 by default (ENC-993); pin `pipeline: "line2d@1"` to opt out. Needs `x` and `y`; `color` sets a constant colour. Stroke width is not a manifest channel.

| param | type | required | constraints | doc |
|---|---|---|---|---|
| `id` | string | yes | non-empty | The mark id. |
| `from` | string | yes | non-empty | The source id the mark draws from. |
| `pipeline` | string |  |  | Optional pin of the mark's pipeline; must be the mark's own (a line may pin `line2d@1` to opt out of `lineAA@1`). |
| `encoding` | object | yes | keys: `x`, `y`, `x2`, `y2`, `yOpen`, `open`, `yHigh`, `high`, `yLow`, `low`, `yClose`, `close`, `width`, `size`, `color` | Channel -> binding. The key set is closed; an unknown key is an error. |
| `encoding.*` | object |  |  | A channel binding: { scale?, field } \| { value } ; for `color`: { value: "#rrggbb" } or, on a candle, { condition: { value: up }, value: down }. |
| `encoding.*.field` | string |  |  | A column of the mark's source. |
| `encoding.*.scale` | string |  |  | A scale id; omitted => identity. |
| `encoding.*.value` | string \| number |  |  | A constant: a number for a position/size channel, a hex string for `color`. |
| `encoding.*.condition` | object |  |  | `color` only: the up colour of a candle. |
| `encoding.*.condition.value` | string | yes |  | Hex colour. |

References:

- `from` names a **data** entry
- `encoding.*.scale` names a **scale** entry

Example:

```json
{
  "version": "dc-manifest/1",
  "id": "ex-mark-line",
  "data": {
    "sources": [{
        "id": "d",
        "columns": {
          "x": {
            "dtype": "f32"
          },
          "y": {
            "dtype": "f32"
          }
        }
      }]
  },
  "scales": [{
      "id": "s",
      "type": "linear",
      "range": "height"
    }],
  "marks": [{
      "id": "l",
      "type": "line",
      "from": "d",
      "encoding": {
        "x": {
          "field": "x"
        },
        "y": {
          "scale": "s",
          "field": "y"
        },
        "color": {
          "value": "#ffb300"
        }
      }
    }],
  "fit": [{
      "type": "lifetime",
      "scale": "s"
    }]
}
```

<a id="mark.point@1"></a>
### `mark.point@1`

Category: **mark**

One point per row on the points@1 pipeline. Needs `x` and `y`; `size` (alias `width`) sets the point size and `color` a constant colour.

| param | type | required | constraints | doc |
|---|---|---|---|---|
| `id` | string | yes | non-empty | The mark id. |
| `from` | string | yes | non-empty | The source id the mark draws from. |
| `pipeline` | string |  |  | Optional pin of the mark's pipeline; must be the mark's own (a line may pin `line2d@1` to opt out of `lineAA@1`). |
| `encoding` | object | yes | keys: `x`, `y`, `x2`, `y2`, `yOpen`, `open`, `yHigh`, `high`, `yLow`, `low`, `yClose`, `close`, `width`, `size`, `color` | Channel -> binding. The key set is closed; an unknown key is an error. |
| `encoding.*` | object |  |  | A channel binding: { scale?, field } \| { value } ; for `color`: { value: "#rrggbb" } or, on a candle, { condition: { value: up }, value: down }. |
| `encoding.*.field` | string |  |  | A column of the mark's source. |
| `encoding.*.scale` | string |  |  | A scale id; omitted => identity. |
| `encoding.*.value` | string \| number |  |  | A constant: a number for a position/size channel, a hex string for `color`. |
| `encoding.*.condition` | object |  |  | `color` only: the up colour of a candle. |
| `encoding.*.condition.value` | string | yes |  | Hex colour. |

References:

- `from` names a **data** entry
- `encoding.*.scale` names a **scale** entry

Example:

```json
{
  "version": "dc-manifest/1",
  "id": "ex-mark-point",
  "data": {
    "sources": [{
        "id": "d",
        "columns": {
          "x": {
            "dtype": "f32"
          },
          "y": {
            "dtype": "f32"
          }
        }
      }]
  },
  "scales": [{
      "id": "s",
      "type": "linear",
      "domain": [0, 1],
      "range": "width"
    }],
  "marks": [{
      "id": "p",
      "type": "point",
      "from": "d",
      "encoding": {
        "x": {
          "scale": "s",
          "field": "x"
        },
        "y": {
          "field": "y"
        },
        "color": {
          "value": "#42a5f5"
        }
      }
    }]
}
```

<a id="mark.rect@1"></a>
### `mark.rect@1`

Category: **mark**

One instanced rectangle per row on instancedRect@1, spanning `x`..`x2` by `y`..`y2`. All four position channels are required.

| param | type | required | constraints | doc |
|---|---|---|---|---|
| `id` | string | yes | non-empty | The mark id. |
| `from` | string | yes | non-empty | The source id the mark draws from. |
| `pipeline` | string |  |  | Optional pin of the mark's pipeline; must be the mark's own (a line may pin `line2d@1` to opt out of `lineAA@1`). |
| `encoding` | object | yes | keys: `x`, `y`, `x2`, `y2`, `yOpen`, `open`, `yHigh`, `high`, `yLow`, `low`, `yClose`, `close`, `width`, `size`, `color` | Channel -> binding. The key set is closed; an unknown key is an error. |
| `encoding.*` | object |  |  | A channel binding: { scale?, field } \| { value } ; for `color`: { value: "#rrggbb" } or, on a candle, { condition: { value: up }, value: down }. |
| `encoding.*.field` | string |  |  | A column of the mark's source. |
| `encoding.*.scale` | string |  |  | A scale id; omitted => identity. |
| `encoding.*.value` | string \| number |  |  | A constant: a number for a position/size channel, a hex string for `color`. |
| `encoding.*.condition` | object |  |  | `color` only: the up colour of a candle. |
| `encoding.*.condition.value` | string | yes |  | Hex colour. |

References:

- `from` names a **data** entry
- `encoding.*.scale` names a **scale** entry

Example:

```json
{
  "version": "dc-manifest/1",
  "id": "ex-mark-rect",
  "data": {
    "sources": [{
        "id": "d",
        "columns": {
          "x0": {
            "dtype": "f32"
          },
          "x1": {
            "dtype": "f32"
          },
          "y0": {
            "dtype": "f32"
          },
          "y1": {
            "dtype": "f32"
          }
        }
      }]
  },
  "scales": [{
      "id": "s",
      "type": "linear",
      "domain": [0, 1],
      "range": "width"
    }],
  "marks": [{
      "id": "r",
      "type": "rect",
      "from": "d",
      "encoding": {
        "x": {
          "field": "x0"
        },
        "x2": {
          "field": "x1"
        },
        "y": {
          "field": "y0"
        },
        "y2": {
          "field": "y1"
        }
      }
    }]
}
```

<a id="play.frames@1"></a>
### `play.frames@1`

Category: **play**

Play frames along a declared key. The view draws ONE frame at a time: the merged per-key state (the higher watermark wins) of the rows whose `key` value is the frame's, base + n * step for frame n. Every other key maps to space as the marks say. Frames are the key's compact steps, so a step with no rows is an empty frame. The engine reads no clock: until the host moves it the view shows the newest frame held, following the data; the host plays and scrubs with setPlayInput ({"op":"step","by":k}, {"op":"seek","frame":n}, {"op":"live"}) and reads playState. Records merged into any frame — live, or a region reply filling earlier frames — are what that frame shows when played. The fill path and the region form are unchanged (chart-fill SPEC D-z).

| param | type | required | constraints | doc |
|---|---|---|---|---|
| `source` | string | yes | non-empty | The source.stream@1 source to play (its `id`). It must be KEYED (it lists `keys`). |
| `key` | string | yes | non-empty | The stream key frames are played along: time, bucketed at the frame rate. The stream's schema must declare it ORDERED with a compact form; one compact step is one frame. |

References:

- `source` names a **data** entry

Example:

```json
{
  "version": "dc-manifest/1",
  "id": "ex-play-frames",
  "data": {
    "sources": [{
        "id": "book",
        "type": "stream",
        "stream": "depth",
        "keys": ["time", "price", "level"],
        "fields": ["size"],
        "consume": "latestPerBucket"
      }]
  },
  "scales": [{
      "id": "sx",
      "type": "linear",
      "domain": [99, 101],
      "range": "width"
    }, {
      "id": "sy",
      "type": "linear",
      "range": "height"
    }],
  "marks": [{
      "id": "cells",
      "type": "point",
      "from": "book",
      "encoding": {
        "x": {
          "scale": "sx",
          "field": "price"
        },
        "y": {
          "scale": "sy",
          "field": "size"
        }
      }
    }],
  "fit": [{
      "type": "fit.fixed@1",
      "scale": "sy",
      "min": 0,
      "max": 10
    }],
  "follow": {
    "type": "follow.live@1"
  },
  "play": {
    "type": "play.frames@1",
    "source": "book",
    "key": "time"
  }
}
```

<a id="scale.band@1"></a>
### `scale.band@1`

Category: **scale**

An ordinal band scale over a `cat` column: each category gets an equal band of the range, in arrival order of its dictionary code.

| param | type | required | constraints | doc |
|---|---|---|---|---|
| `id` | string | yes | non-empty | The scale id channels refer to. |
| `range` | string \| array |  | one of `width`, `height` | `width` => [0,1]; `height` => [1,0] (screen y grows down); or an explicit [r0, r1] pair. |
| `range[]` | number |  |  |  |
| `domain` | array |  |  | A literal [lo, hi] domain. Exclusive with `domainFrom`. |
| `domain[]` | number |  |  |  |
| `domainFrom` | object |  |  | Auto-domain from a source's column(s), folded each build. Exclusive with `domain`. |
| `domainFrom.data` | string | yes | non-empty | The source id. |
| `domainFrom.field` | string |  |  | One column. |
| `domainFrom.fields` | array |  |  | Columns; this scale binds the first. |
| `domainFrom.fields[]` | string |  |  |  |

References:

- `domainFrom.data` names a **data** entry

Example:

```json
{
  "version": "dc-manifest/1",
  "id": "ex-scale-band",
  "data": {
    "sources": [{
        "id": "d",
        "columns": {
          "k": {
            "dtype": "cat"
          },
          "y": {
            "dtype": "f32"
          }
        }
      }]
  },
  "scales": [{
      "id": "sx",
      "type": "band",
      "domainFrom": {
        "data": "d",
        "field": "k"
      },
      "range": "width"
    }],
  "marks": [{
      "id": "p",
      "type": "point",
      "from": "d",
      "encoding": {
        "x": {
          "scale": "sx",
          "field": "k"
        },
        "y": {
          "field": "y"
        }
      }
    }]
}
```

<a id="scale.linear@1"></a>
### `scale.linear@1`

Category: **scale**

A continuous linear scale over numeric (f32/i32) columns. Its domain is either a literal [lo, hi] or the running union of one or more columns (`domainFrom`), re-folded in O(new rows) on every build; `nice` rounds that domain outward to tick-friendly bounds.

| param | type | required | constraints | doc |
|---|---|---|---|---|
| `id` | string | yes | non-empty | The scale id channels refer to. |
| `range` | string \| array |  | one of `width`, `height` | `width` => [0,1]; `height` => [1,0] (screen y grows down); or an explicit [r0, r1] pair. |
| `range[]` | number |  |  |  |
| `domain` | array |  |  | A literal [lo, hi] domain. Exclusive with `domainFrom`. |
| `domain[]` | number |  |  |  |
| `domainFrom` | object |  |  | Auto-domain from a source's column(s), folded each build. Exclusive with `domain`. |
| `domainFrom.data` | string | yes | non-empty | The source id. |
| `domainFrom.field` | string |  |  | One column. |
| `domainFrom.fields` | array |  |  | Several columns; the domain is their union. |
| `domainFrom.fields[]` | string |  |  |  |
| `nice` | bool |  |  | Round the auto-domain outward to nice bounds. |

References:

- `domainFrom.data` names a **data** entry

Example:

```json
{
  "version": "dc-manifest/1",
  "id": "ex-scale-linear",
  "data": {
    "sources": [{
        "id": "d",
        "columns": {
          "x": {
            "dtype": "f32"
          },
          "y": {
            "dtype": "f32"
          }
        }
      }]
  },
  "scales": [{
      "id": "sx",
      "type": "linear",
      "domainFrom": {
        "data": "d",
        "fields": ["x"]
      },
      "range": "width",
      "nice": true
    }, {
      "id": "sy",
      "type": "linear",
      "range": "height"
    }],
  "marks": [{
      "id": "p",
      "type": "point",
      "from": "d",
      "encoding": {
        "x": {
          "scale": "sx",
          "field": "x"
        },
        "y": {
          "scale": "sy",
          "field": "y"
        }
      }
    }],
  "fit": [{
      "type": "lifetime",
      "scale": "sy"
    }]
}
```

<a id="scale.point@1"></a>
### `scale.point@1`

Category: **scale**

An ordinal point scale over a `cat` column: each category maps to one evenly spaced point of the range (a band scale with zero bandwidth).

| param | type | required | constraints | doc |
|---|---|---|---|---|
| `id` | string | yes | non-empty | The scale id channels refer to. |
| `range` | string \| array |  | one of `width`, `height` | `width` => [0,1]; `height` => [1,0] (screen y grows down); or an explicit [r0, r1] pair. |
| `range[]` | number |  |  |  |
| `domain` | array |  |  | A literal [lo, hi] domain. Exclusive with `domainFrom`. |
| `domain[]` | number |  |  |  |
| `domainFrom` | object |  |  | Auto-domain from a source's column(s), folded each build. Exclusive with `domain`. |
| `domainFrom.data` | string | yes | non-empty | The source id. |
| `domainFrom.field` | string |  |  | One column. |
| `domainFrom.fields` | array |  |  | Columns; this scale binds the first. |
| `domainFrom.fields[]` | string |  |  |  |

References:

- `domainFrom.data` names a **data** entry

Example:

```json
{
  "version": "dc-manifest/1",
  "id": "ex-scale-point",
  "data": {
    "sources": [{
        "id": "d",
        "columns": {
          "k": {
            "dtype": "cat"
          },
          "y": {
            "dtype": "f32"
          }
        }
      }]
  },
  "scales": [{
      "id": "sx",
      "type": "point",
      "domainFrom": {
        "data": "d",
        "field": "k"
      },
      "range": "width"
    }],
  "marks": [{
      "id": "p",
      "type": "point",
      "from": "d",
      "encoding": {
        "x": {
          "scale": "sx",
          "field": "k"
        },
        "y": {
          "field": "y"
        }
      }
    }]
}
```

<a id="scale.time@1"></a>
### `scale.time@1`

Category: **scale**

A time scale over an i64 epoch-ms `timestamp` column, or over a source.stream@1 source's ordinal `x` lane (its bar number). Timestamps: domain maths runs in f64 against a CPU-held base epoch, so positions never pass through an overflowing f32 epoch-ms. A stream's x: the stream schema's timeBasis gives each bar its wall-clock time, t = baseMs + x * periodMs, and axis ticks are placed and labelled in that time; the domain, a literal `domain` and the view window stay in bars (the x lane's units). A stream whose schema has no timeBasis is refused by name. A KEYED stream's event-time key: its clock is the key's declared encoding (int64 nanoseconds of event time) — in compact form the column is the step count n and t = base + n * step; in full form it is whole grid steps (1 ns with no grid) from the first value the stream delivers, and the clock carries that base; the domain and window stay in the column's units. Any other key is refused by name. One scale maps timestamps or one stream column's clock, not both. Binds the first `domainFrom` field.

| param | type | required | constraints | doc |
|---|---|---|---|---|
| `id` | string | yes | non-empty | The scale id channels refer to. |
| `range` | string \| array |  | one of `width`, `height` | `width` => [0,1]; `height` => [1,0] (screen y grows down); or an explicit [r0, r1] pair. |
| `range[]` | number |  |  |  |
| `domain` | array |  |  | A literal [lo, hi] domain. Exclusive with `domainFrom`. |
| `domain[]` | number |  |  |  |
| `domainFrom` | object |  |  | Auto-domain from a source's column(s), folded each build. Exclusive with `domain`. |
| `domainFrom.data` | string | yes | non-empty | The source id. |
| `domainFrom.field` | string |  |  | One column. |
| `domainFrom.fields` | array |  |  | Columns; this scale binds the first. |
| `domainFrom.fields[]` | string |  |  |  |

References:

- `domainFrom.data` names a **data** entry

Example:

```json
{
  "version": "dc-manifest/1",
  "id": "ex-scale-time",
  "data": {
    "sources": [{
        "id": "bars",
        "type": "stream",
        "stream": "bars",
        "fields": ["o", "h", "l", "c"],
        "consume": "latestPerBucket"
      }]
  },
  "scales": [{
      "id": "xt",
      "type": "time",
      "domain": [0, 60],
      "range": "width"
    }, {
      "id": "sy",
      "type": "linear",
      "range": "height"
    }],
  "marks": [{
      "id": "candles",
      "type": "candle",
      "from": "bars",
      "pipeline": "instancedCandle@1",
      "encoding": {
        "x": {
          "scale": "xt",
          "field": "x"
        },
        "yOpen": {
          "scale": "sy",
          "field": "o"
        },
        "yClose": {
          "scale": "sy",
          "field": "c"
        },
        "yHigh": {
          "scale": "sy",
          "field": "h"
        },
        "yLow": {
          "scale": "sy",
          "field": "l"
        },
        "width": {
          "value": 0.4
        }
      }
    }],
  "fit": [{
      "type": "fit.visibleX@1",
      "scale": "sy"
    }],
  "follow": {
    "type": "follow.live@1"
  }
}
```

<a id="source.columns@1"></a>
### `source.columns@1`

Category: **data**

A data source declared as a table of typed columns (the v0 source). Each column is backed by its own buffer; the ingest feed appends that column's bytes to it. The source's id is what marks (`from`) and scales (`domainFrom.data`) refer to.

| param | type | required | constraints | doc |
|---|---|---|---|---|
| `id` | string | yes | non-empty | The source id marks and scales refer to. |
| `kind` | string |  |  | A free label describing the source (v0 manifests say `stream`). Not interpreted. |
| `stream` | object |  |  | The §6.2 stream block: { rowKey?, columns }. |
| `stream.rowKey` | string |  |  | The column rows are keyed by; must be declared. |
| `stream.columns` | object | yes |  | Column name -> column. |
| `stream.columns.*` | object |  |  | One typed column: { dtype, from?, role? }. |
| `stream.columns.*.dtype` | string |  | one of `f32`, `i32`, `cat`, `timestamp`, `list` | Column dtype. Optional; f32 when omitted. |
| `stream.columns.*.from` | string |  |  | Where the column is pivoted from, e.g. `rowKey` or `field:close`. Documentation for the ingest side; the engine does not interpret it. |
| `stream.columns.*.role` | string |  |  | A free label (e.g. `time`). Not interpreted. |
| `columns` | object |  |  | Column name -> column (the flat form; use this or `stream.columns`, not both). |
| `columns.*` | object |  |  | One typed column: { dtype, from?, role? }. |
| `columns.*.dtype` | string |  | one of `f32`, `i32`, `cat`, `timestamp`, `list` | Column dtype. Optional; f32 when omitted. |
| `columns.*.from` | string |  |  | Where the column is pivoted from, e.g. `rowKey` or `field:close`. Documentation for the ingest side; the engine does not interpret it. |
| `columns.*.role` | string |  |  | A free label (e.g. `time`). Not interpreted. |

Example:

```json
{
  "version": "dc-manifest/1",
  "id": "ex-source-columns",
  "data": {
    "sources": [{
        "id": "d",
        "type": "columns",
        "columns": {
          "x": {
            "dtype": "f32"
          },
          "y": {
            "dtype": "f32"
          }
        }
      }]
  },
  "scales": [{
      "id": "s",
      "type": "linear",
      "domain": [0, 1],
      "range": "width"
    }],
  "marks": [{
      "id": "p",
      "type": "point",
      "from": "d",
      "encoding": {
        "x": {
          "field": "x"
        },
        "y": {
          "field": "y"
        }
      }
    }]
}
```

<a id="source.stream@1"></a>
### `source.stream@1`

Category: **data**

A data source bound to a logical stream by name. The host binds the name to a binary channel through the stream's schema (registerStreamSchema), and de-interleaves each record [x][field...] into this source's columns (ingestFrame): `x`, the record's x lane, then one f32 column per listed field. Every listed field must be one the schema carries, and `kind`, when given, must equal the schema's; a mismatch fails naming the field or kind. Frames on a buffer id no schema names are counted and dropped. `consume` (required, no default) declares how repeated records for one bucket are consumed: `latestPerBucket` keys rows by `x` and rewrites a held bucket's row in place (last write wins), so a stream that re-emits a bucket as it updates draws one bar holding the latest values; `append` keeps every record as its own row. A stream in the KEYED record layout is bound with `keys` (the key columns, before the fields; no `x`): one row per key tuple, sorted by it, and a record replaces a held row only when its watermark is higher, never by arrival order (`consume` must be `latestPerBucket`). `keyForm` picks, per key, the exact step count (`compact`) or the value (`full`) among the forms the schema declares; for an ordered key whose schema offers no compact form but a grid, `{"form":"compact","base":<value>}` declares one (step = the grid; records still arrive full).

| param | type | required | constraints | doc |
|---|---|---|---|---|
| `id` | string | yes | non-empty | The source id marks and scales refer to. |
| `stream` | string | yes | non-empty | The logical stream name, as the stream schema's `name` carries it (e.g. `bars`). Never a buffer id or a request id. |
| `fields` | array | yes |  | The stream fields this source uses, by name (e.g. `["o","h","l","c"]`). Each becomes an f32 column of that name; the record's x lane is always the column `x`, so `x` is not listed. Every field must be one the bound schema carries. |
| `fields[]` | string | yes | non-empty | A stream field name. |
| `kind` | string |  | non-empty | Optional. The data type the stream must be (the schema's `kind`, e.g. `ohlc-bars`); a schema of another kind does not bind. |
| `consume` | string | yes | one of `latestPerBucket`, `append` | Required, no default. How repeated records for one bucket (equal x) are consumed: `latestPerBucket` rewrites the held row IN PLACE, last write wins (one bar per bucket; also absorbs a replay that overlaps received buckets); `append` keeps every record as a new row. |
| `keys` | array |  |  | Only for a stream in the KEYED record layout, and then required (non-empty). The stream keys this source uses as columns, by name (e.g. `["time","price"]`); each becomes an f32 column of that name, before the fields, and there is no `x` column. Rows are one per key tuple; a record replaces a held row only when its watermark is higher (arrival order never decides; an equal watermark keeps the held value). Requires `consume` `latestPerBucket`. |
| `keys[]` | string | yes | non-empty | A stream key name. |
| `keyForm` | object |  |  | Optional. Per listed key, the form its column holds, among those the stream schema declares: `compact` is the exact step count n (value = base + n * step, like a bar number), `full` the value (the event-time key's as exact grid steps from the first value the stream delivers; any other key's narrowed to f32). Absent: the form the records carry. For an ORDERED key whose schema offers no compact form but declares a grid, the view declares one: `{"form":"compact","base":<value>}` holds n = (value - base) / grid, with the schema's grid as the step; the records still carry the full value, and region requests stay in the key's own units. Refused when the schema offers its own compact form or no grid. |
| `keyForm.*` | string \| object |  | one of `full`, `compact` | `full` or `compact`, or a declared compact form. |
| `keyForm.*.form` | string | yes | one of `compact` | `compact`. |
| `keyForm.*.base` | string \| number | yes |  | Step 0's value, in the key's own units: an INT64 key's as an integer literal or a decimal string (both exact), a FLOAT64 key's as a number. |

Example:

```json
{
  "version": "dc-manifest/1",
  "id": "ex-source-stream",
  "data": {
    "sources": [{
        "id": "bars",
        "type": "stream",
        "stream": "bars",
        "fields": ["o", "h", "l", "c"],
        "consume": "latestPerBucket"
      }]
  },
  "scales": [{
      "id": "sx",
      "type": "linear",
      "domainFrom": {
        "data": "bars",
        "field": "x"
      },
      "range": "width"
    }, {
      "id": "sy",
      "type": "linear",
      "range": "height"
    }],
  "marks": [{
      "id": "candles",
      "type": "candle",
      "from": "bars",
      "pipeline": "instancedCandle@1",
      "encoding": {
        "x": {
          "scale": "sx",
          "field": "x"
        },
        "yOpen": {
          "scale": "sy",
          "field": "o"
        },
        "yClose": {
          "scale": "sy",
          "field": "c"
        },
        "yHigh": {
          "scale": "sy",
          "field": "h"
        },
        "yLow": {
          "scale": "sy",
          "field": "l"
        },
        "width": {
          "value": 0.4
        }
      }
    }],
  "fit": [{
      "type": "fit.lifetime@1",
      "scale": "sy"
    }]
}
```

<a id="transform.aggregate@1"></a>
### `transform.aggregate@1`

Category: **data**

Groups the input by `groupBy` and reduces each group to one row: the group keys plus one column per measure in `ops`.

| param | type | required | constraints | doc |
|---|---|---|---|---|
| `id` | string | yes | non-empty | The transform id; its output is a dataset marks (`from`) and scales (`domainFrom.data`) name like a source. Shares one namespace with the data sources. |
| `in` | string | yes | non-empty | The input dataset: a data source or another transform, in any order (a cycle is an error). |
| `stream` | object |  |  | The streaming class + cadence (§6.1 #4). A class-3 node (globalRecompute / global / baseline) whose cadence is not `perFrame` downgrades every mark drawing from it (a warning). |
| `stream.class` | string |  | one of `incremental`, `windowed`, `globalRecompute`, `global`, `baseline` | The streaming class. |
| `stream.cadence` | string \| object |  |  | `perFrame`, `onHop`, ... or a cadence descriptor object of numbers (e.g. { debounceMs: 100 }). |
| `stream.cadence.*` | number |  |  |  |
| `aggregate` | object | yes |  | { groupBy?, ops? }. |
| `aggregate.groupBy` | array |  |  | The grouping columns. |
| `aggregate.groupBy[]` | string |  |  |  |
| `aggregate.ops` | array |  |  | The measures, one output column each. |
| `aggregate.ops[]` | object |  |  | { agg?, field?, as? }. |
| `aggregate.ops[].agg` | string |  | one of `count`, `sum`, `mean`, `min`, `max`, `median`, `p50`, `first`, `last` | The reducer; count when omitted. first/last are typed as min/max. |
| `aggregate.ops[].field` | string |  |  | The input column. |
| `aggregate.ops[].as` | string |  |  | The output column. |

References:

- `in` names a **data** entry

Example:

```json
{
  "version": "dc-manifest/1",
  "id": "ex-transform-aggregate",
  "data": {
    "sources": [{
        "id": "d",
        "columns": {
          "k": {
            "dtype": "cat"
          },
          "x": {
            "dtype": "f32"
          },
          "y": {
            "dtype": "f32"
          }
        }
      }]
  },
  "transforms": [{
      "id": "g",
      "in": "d",
      "op": "aggregate",
      "aggregate": {
        "groupBy": ["k"],
        "ops": [{
            "field": "y",
            "agg": "sum",
            "as": "total"
          }]
      }
    }],
  "scales": [{
      "id": "s",
      "type": "linear",
      "domain": [0, 1],
      "range": "width"
    }],
  "marks": [{
      "id": "p",
      "type": "point",
      "from": "d",
      "encoding": {
        "x": {
          "field": "x"
        },
        "y": {
          "field": "y"
        }
      }
    }]
}
```

<a id="transform.bin@1"></a>
### `transform.bin@1`

Category: **data**

Adds one column, `as`, holding the bucket each row's `field` falls in (fixed `step`, or at most `maxbins` nice buckets).

| param | type | required | constraints | doc |
|---|---|---|---|---|
| `id` | string | yes | non-empty | The transform id; its output is a dataset marks (`from`) and scales (`domainFrom.data`) name like a source. Shares one namespace with the data sources. |
| `in` | string | yes | non-empty | The input dataset: a data source or another transform, in any order (a cycle is an error). |
| `stream` | object |  |  | The streaming class + cadence (§6.1 #4). A class-3 node (globalRecompute / global / baseline) whose cadence is not `perFrame` downgrades every mark drawing from it (a warning). |
| `stream.class` | string |  | one of `incremental`, `windowed`, `globalRecompute`, `global`, `baseline` | The streaming class. |
| `stream.cadence` | string \| object |  |  | `perFrame`, `onHop`, ... or a cadence descriptor object of numbers (e.g. { debounceMs: 100 }). |
| `stream.cadence.*` | number |  |  |  |
| `bin` | object | yes |  | { field, as, step? \| maxbins? }. |
| `bin.field` | string | yes | non-empty | The input column. |
| `bin.as` | string | yes | non-empty | The bucket column name. |
| `bin.step` | number |  |  | A fixed bucket width. |
| `bin.maxbins` | number |  | integer; in [1, 1000000] | At most this many nice buckets (10 when neither `step` nor `maxbins` is given). |

References:

- `in` names a **data** entry

Example:

```json
{
  "version": "dc-manifest/1",
  "id": "ex-transform-bin",
  "data": {
    "sources": [{
        "id": "d",
        "columns": {
          "x": {
            "dtype": "f32"
          },
          "y": {
            "dtype": "f32"
          }
        }
      }]
  },
  "transforms": [{
      "id": "b",
      "in": "d",
      "op": "bin",
      "bin": {
        "field": "x",
        "maxbins": 5,
        "as": "bucket"
      }
    }],
  "scales": [{
      "id": "s",
      "type": "linear",
      "domain": [0, 1],
      "range": "width"
    }],
  "marks": [{
      "id": "p",
      "type": "point",
      "from": "d",
      "encoding": {
        "x": {
          "field": "x"
        },
        "y": {
          "field": "y"
        }
      }
    }]
}
```

<a id="transform.customCompute@1"></a>
### `transform.customCompute@1`

Category: **data**

A sandboxed WGSL compute kernel (§5.3). Its output columns are its declared output bindings; a kernel over any sandbox limit (workgroup size, bindings, output caps, ...) is refused at load, never partly run.

| param | type | required | constraints | doc |
|---|---|---|---|---|
| `id` | string | yes | non-empty | The transform id; its output is a dataset marks (`from`) and scales (`domainFrom.data`) name like a source. Shares one namespace with the data sources. |
| `in` | string | yes | non-empty | The input dataset: a data source or another transform, in any order (a cycle is an error). |
| `stream` | object |  |  | The streaming class + cadence (§6.1 #4). A class-3 node (globalRecompute / global / baseline) whose cadence is not `perFrame` downgrades every mark drawing from it (a warning). |
| `stream.class` | string |  | one of `incremental`, `windowed`, `globalRecompute`, `global`, `baseline` | The streaming class. |
| `stream.cadence` | string \| object |  |  | `perFrame`, `onHop`, ... or a cadence descriptor object of numbers (e.g. { debounceMs: 100 }). |
| `stream.cadence.*` | number |  |  |  |
| `customCompute` | object | yes |  | { wgsl, entryPoint?, sharedBytes?, inputs?, outputs?, dispatch?, recomputePolicy? } (§5.3). |
| `customCompute.wgsl` | string | yes | non-empty | The kernel source; must carry a static @workgroup_size. |
| `customCompute.entryPoint` | string |  |  | main when omitted. |
| `customCompute.sharedBytes` | number |  | integer; in [0, 4294967295] | Workgroup memory bytes. |
| `customCompute.inputs` | array |  |  | Input bindings. |
| `customCompute.inputs[]` | object |  |  | One input binding. |
| `customCompute.inputs[].binding` | number |  | integer; in [0, 4294967295] | The WGSL @binding index. |
| `customCompute.inputs[].name` | string |  |  | The kernel's name for it (the column when omitted). |
| `customCompute.inputs[].column` | string |  |  | The input column it reads. |
| `customCompute.inputs[].dtype` | string |  | one of `f32`, `f16`, `i32`, `u32` | f32 when omitted. |
| `customCompute.outputs` | array |  |  | Output bindings; they are the output columns. |
| `customCompute.outputs[]` | object |  |  | One output binding. |
| `customCompute.outputs[].binding` | number |  | integer; in [0, 4294967295] | The WGSL @binding index. |
| `customCompute.outputs[].name` | string |  |  | The output column name. |
| `customCompute.outputs[].column` | string |  |  | Alias of `name`. |
| `customCompute.outputs[].dtype` | string |  | one of `f32`, `f16`, `i32`, `u32` | f32 when omitted. |
| `customCompute.outputs[].cap` | number |  | integer; in [0, 4294967295] | The element cap of the output. |
| `customCompute.outputs[].capElements` | number |  | integer; in [0, 4294967295] | Alias of `cap`. |
| `customCompute.outputs[].length` | number |  | integer; in [0, 4294967295] | Alias of `cap`. |
| `customCompute.outputs[].variableCardinality` | bool |  |  | The kernel writes fewer than `cap` rows. |
| `customCompute.dispatch` | object |  |  | { x, y, z } workgroups. |
| `customCompute.dispatch.x` | number |  | integer; in [0, 4294967295] | x workgroups. |
| `customCompute.dispatch.y` | number |  | integer; in [0, 4294967295] | y workgroups. |
| `customCompute.dispatch.z` | number |  | integer; in [0, 4294967295] | z workgroups. |
| `customCompute.recomputePolicy` | object |  |  | { onHop }. |
| `customCompute.recomputePolicy.onHop` | number |  | integer; in [0, 4294967295] | Recompute every N rows instead of every frame. |

References:

- `in` names a **data** entry

Example:

```json
{
  "version": "dc-manifest/1",
  "id": "ex-transform-customCompute",
  "data": {
    "sources": [{
        "id": "d",
        "columns": {
          "x": {
            "dtype": "f32"
          },
          "y": {
            "dtype": "f32"
          }
        }
      }]
  },
  "transforms": [{
      "id": "k",
      "in": "d",
      "op": "customCompute",
      "customCompute": {
        "wgsl": "@group(0) @binding(0) var<storage, read> y : array<f32>;\n@group(0) @binding(1) var<storage, read_write> m : array<f32>;\n@compute @workgroup_size(64) fn main() { m[0] = y[0]; }\n",
        "inputs": [{
            "binding": 0,
            "column": "y",
            "dtype": "f32"
          }],
        "outputs": [{
            "binding": 1,
            "name": "m",
            "dtype": "f32",
            "cap": 4096
          }],
        "dispatch": {
          "x": 64,
          "y": 1,
          "z": 1
        }
      }
    }],
  "scales": [{
      "id": "s",
      "type": "linear",
      "domain": [0, 1],
      "range": "width"
    }],
  "marks": [{
      "id": "p",
      "type": "point",
      "from": "d",
      "encoding": {
        "x": {
          "field": "x"
        },
        "y": {
          "field": "y"
        }
      }
    }]
}
```

<a id="transform.filter@1"></a>
### `transform.filter@1`

Category: **data**

Keeps the rows of its input for which a predicate expression over the input's columns holds. The output has the input's columns.

| param | type | required | constraints | doc |
|---|---|---|---|---|
| `id` | string | yes | non-empty | The transform id; its output is a dataset marks (`from`) and scales (`domainFrom.data`) name like a source. Shares one namespace with the data sources. |
| `in` | string | yes | non-empty | The input dataset: a data source or another transform, in any order (a cycle is an error). |
| `stream` | object |  |  | The streaming class + cadence (§6.1 #4). A class-3 node (globalRecompute / global / baseline) whose cadence is not `perFrame` downgrades every mark drawing from it (a warning). |
| `stream.class` | string |  | one of `incremental`, `windowed`, `globalRecompute`, `global`, `baseline` | The streaming class. |
| `stream.cadence` | string \| object |  |  | `perFrame`, `onHop`, ... or a cadence descriptor object of numbers (e.g. { debounceMs: 100 }). |
| `stream.cadence.*` | number |  |  |  |
| `filter` | string \| object | yes |  | The predicate: a bare expression string, or { expr } / { predicate }. |
| `filter.expr` | string |  |  | The predicate expression. |
| `filter.predicate` | string |  |  | Alias of `expr`. |

References:

- `in` names a **data** entry

Example:

```json
{
  "version": "dc-manifest/1",
  "id": "ex-transform-filter",
  "data": {
    "sources": [{
        "id": "d",
        "columns": {
          "x": {
            "dtype": "f32"
          },
          "y": {
            "dtype": "f32"
          }
        }
      }]
  },
  "transforms": [{
      "id": "pos",
      "in": "d",
      "op": "filter",
      "filter": {
        "expr": "y > 0"
      }
    }],
  "scales": [{
      "id": "s",
      "type": "linear",
      "domain": [0, 1],
      "range": "width"
    }],
  "marks": [{
      "id": "p",
      "type": "point",
      "from": "d",
      "encoding": {
        "x": {
          "field": "x"
        },
        "y": {
          "field": "y"
        }
      }
    }]
}
```

<a id="transform.formula@1"></a>
### `transform.formula@1`

Category: **data**

Adds one column, `as`, computed per row by an expression over the input's columns. The output is the input's columns plus `as`.

| param | type | required | constraints | doc |
|---|---|---|---|---|
| `id` | string | yes | non-empty | The transform id; its output is a dataset marks (`from`) and scales (`domainFrom.data`) name like a source. Shares one namespace with the data sources. |
| `in` | string | yes | non-empty | The input dataset: a data source or another transform, in any order (a cycle is an error). |
| `stream` | object |  |  | The streaming class + cadence (§6.1 #4). A class-3 node (globalRecompute / global / baseline) whose cadence is not `perFrame` downgrades every mark drawing from it (a warning). |
| `stream.class` | string |  | one of `incremental`, `windowed`, `globalRecompute`, `global`, `baseline` | The streaming class. |
| `stream.cadence` | string \| object |  |  | `perFrame`, `onHop`, ... or a cadence descriptor object of numbers (e.g. { debounceMs: 100 }). |
| `stream.cadence.*` | number |  |  |  |
| `formula` | object | yes |  | { expr, as }. |
| `formula.expr` | string | yes | non-empty | An expression over the input's columns. |
| `formula.as` | string | yes | non-empty | The output column name. |

References:

- `in` names a **data** entry

Example:

```json
{
  "version": "dc-manifest/1",
  "id": "ex-transform-formula",
  "data": {
    "sources": [{
        "id": "d",
        "columns": {
          "x": {
            "dtype": "f32"
          },
          "y": {
            "dtype": "f32"
          }
        }
      }]
  },
  "transforms": [{
      "id": "dbl",
      "in": "d",
      "op": "formula",
      "formula": {
        "expr": "y*2",
        "as": "y2"
      }
    }],
  "scales": [{
      "id": "s",
      "type": "linear",
      "domain": [0, 1],
      "range": "width"
    }],
  "marks": [{
      "id": "p",
      "type": "point",
      "from": "d",
      "encoding": {
        "x": {
          "field": "x"
        },
        "y": {
          "field": "y"
        }
      }
    }]
}
```

<a id="transform.join@1"></a>
### `transform.join@1`

Category: **data**

Looks rows of a second dataset (`from`) up by key: each input row whose `on` column matches the right dataset's `key` gets the right row's `fields`, prefixed by `as`. The output is the input's columns plus the looked-up ones.

| param | type | required | constraints | doc |
|---|---|---|---|---|
| `id` | string | yes | non-empty | The transform id; its output is a dataset marks (`from`) and scales (`domainFrom.data`) name like a source. Shares one namespace with the data sources. |
| `in` | string | yes | non-empty | The input dataset: a data source or another transform, in any order (a cycle is an error). |
| `stream` | object |  |  | The streaming class + cadence (§6.1 #4). A class-3 node (globalRecompute / global / baseline) whose cadence is not `perFrame` downgrades every mark drawing from it (a warning). |
| `stream.class` | string |  | one of `incremental`, `windowed`, `globalRecompute`, `global`, `baseline` | The streaming class. |
| `stream.cadence` | string \| object |  |  | `perFrame`, `onHop`, ... or a cadence descriptor object of numbers (e.g. { debounceMs: 100 }). |
| `stream.cadence.*` | number |  |  |  |
| `join` | object | yes |  | { from, key, on?, as?, fields? }. |
| `join.from` | string | yes | non-empty | The right (lookup) dataset: a source or a transform. |
| `join.key` | string | yes | non-empty | The right dataset's key column. |
| `join.on` | string |  |  | The left key column. |
| `join.as` | string |  |  | The prefix of the looked-up columns (the left key when omitted). |
| `join.fields` | array |  |  | The right columns to bring over. |
| `join.fields[]` | string |  |  |  |

References:

- `in` names a **data** entry
- `join.from` names a **data** entry

Example:

```json
{
  "version": "dc-manifest/1",
  "id": "ex-transform-join",
  "data": {
    "sources": [{
        "id": "d",
        "columns": {
          "k": {
            "dtype": "cat"
          },
          "x": {
            "dtype": "f32"
          },
          "y": {
            "dtype": "f32"
          }
        }
      }, {
        "id": "meta",
        "columns": {
          "k": {
            "dtype": "cat"
          },
          "w": {
            "dtype": "f32"
          }
        }
      }]
  },
  "transforms": [{
      "id": "j",
      "in": "d",
      "op": "join",
      "join": {
        "from": "meta",
        "key": "k",
        "on": "k",
        "fields": ["w"]
      }
    }],
  "scales": [{
      "id": "s",
      "type": "linear",
      "domain": [0, 1],
      "range": "width"
    }],
  "marks": [{
      "id": "p",
      "type": "point",
      "from": "d",
      "encoding": {
        "x": {
          "field": "x"
        },
        "y": {
          "field": "y"
        }
      }
    }]
}
```

<a id="transform.lookup@1"></a>
### `transform.lookup@1`

Category: **data**

Looks rows of a second dataset (`from`) up by key: each input row whose `on` column matches the right dataset's `key` gets the right row's `fields`, prefixed by `as`. The output is the input's columns plus the looked-up ones. (`lookup` is the same node as `join`.)

| param | type | required | constraints | doc |
|---|---|---|---|---|
| `id` | string | yes | non-empty | The transform id; its output is a dataset marks (`from`) and scales (`domainFrom.data`) name like a source. Shares one namespace with the data sources. |
| `in` | string | yes | non-empty | The input dataset: a data source or another transform, in any order (a cycle is an error). |
| `stream` | object |  |  | The streaming class + cadence (§6.1 #4). A class-3 node (globalRecompute / global / baseline) whose cadence is not `perFrame` downgrades every mark drawing from it (a warning). |
| `stream.class` | string |  | one of `incremental`, `windowed`, `globalRecompute`, `global`, `baseline` | The streaming class. |
| `stream.cadence` | string \| object |  |  | `perFrame`, `onHop`, ... or a cadence descriptor object of numbers (e.g. { debounceMs: 100 }). |
| `stream.cadence.*` | number |  |  |  |
| `lookup` | object | yes |  | { from, key, on?, as?, fields? }. |
| `lookup.from` | string | yes | non-empty | The right (lookup) dataset: a source or a transform. |
| `lookup.key` | string | yes | non-empty | The right dataset's key column. |
| `lookup.on` | string |  |  | The left key column. |
| `lookup.as` | string |  |  | The prefix of the looked-up columns (the left key when omitted). |
| `lookup.fields` | array |  |  | The right columns to bring over. |
| `lookup.fields[]` | string |  |  |  |

References:

- `in` names a **data** entry
- `lookup.from` names a **data** entry

Example:

```json
{
  "version": "dc-manifest/1",
  "id": "ex-transform-lookup",
  "data": {
    "sources": [{
        "id": "d",
        "columns": {
          "k": {
            "dtype": "cat"
          },
          "x": {
            "dtype": "f32"
          },
          "y": {
            "dtype": "f32"
          }
        }
      }, {
        "id": "meta",
        "columns": {
          "k": {
            "dtype": "cat"
          },
          "w": {
            "dtype": "f32"
          }
        }
      }]
  },
  "transforms": [{
      "id": "j",
      "in": "d",
      "op": "lookup",
      "lookup": {
        "from": "meta",
        "key": "k",
        "on": "k",
        "fields": ["w"]
      }
    }],
  "scales": [{
      "id": "s",
      "type": "linear",
      "domain": [0, 1],
      "range": "width"
    }],
  "marks": [{
      "id": "p",
      "type": "point",
      "from": "d",
      "encoding": {
        "x": {
          "field": "x"
        },
        "y": {
          "field": "y"
        }
      }
    }]
}
```

<a id="transform.sample@1"></a>
### `transform.sample@1`

Category: **data**

Downsamples an (x, y) series to at most `budget` rows while preserving its visual shape. The output has the input's columns.

| param | type | required | constraints | doc |
|---|---|---|---|---|
| `id` | string | yes | non-empty | The transform id; its output is a dataset marks (`from`) and scales (`domainFrom.data`) name like a source. Shares one namespace with the data sources. |
| `in` | string | yes | non-empty | The input dataset: a data source or another transform, in any order (a cycle is an error). |
| `stream` | object |  |  | The streaming class + cadence (§6.1 #4). A class-3 node (globalRecompute / global / baseline) whose cadence is not `perFrame` downgrades every mark drawing from it (a warning). |
| `stream.class` | string |  | one of `incremental`, `windowed`, `globalRecompute`, `global`, `baseline` | The streaming class. |
| `stream.cadence` | string \| object |  |  | `perFrame`, `onHop`, ... or a cadence descriptor object of numbers (e.g. { debounceMs: 100 }). |
| `stream.cadence.*` | number |  |  |  |
| `sample` | object | yes |  | { x, y, budget? }. |
| `sample.x` | string | yes | non-empty | The x column. |
| `sample.y` | string | yes | non-empty | The y column. |
| `sample.budget` | number |  | integer; in [1, 4294967295] | At most this many output rows (1000 when omitted). |

References:

- `in` names a **data** entry

Example:

```json
{
  "version": "dc-manifest/1",
  "id": "ex-transform-sample",
  "data": {
    "sources": [{
        "id": "d",
        "columns": {
          "x": {
            "dtype": "f32"
          },
          "y": {
            "dtype": "f32"
          }
        }
      }]
  },
  "transforms": [{
      "id": "ds",
      "in": "d",
      "op": "sample",
      "sample": {
        "x": "x",
        "y": "y",
        "budget": 500
      }
    }],
  "scales": [{
      "id": "s",
      "type": "linear",
      "domain": [0, 1],
      "range": "width"
    }],
  "marks": [{
      "id": "p",
      "type": "point",
      "from": "d",
      "encoding": {
        "x": {
          "field": "x"
        },
        "y": {
          "field": "y"
        }
      }
    }]
}
```

<a id="transform.sort@1"></a>
### `transform.sort@1`

Category: **data**

Reorders the input's rows by a key column, or — with `as` — keeps the order and adds the rows' rank as a column. A global recompute: every row can move on every update.

| param | type | required | constraints | doc |
|---|---|---|---|---|
| `id` | string | yes | non-empty | The transform id; its output is a dataset marks (`from`) and scales (`domainFrom.data`) name like a source. Shares one namespace with the data sources. |
| `in` | string | yes | non-empty | The input dataset: a data source or another transform, in any order (a cycle is an error). |
| `stream` | object |  |  | The streaming class + cadence (§6.1 #4). A class-3 node (globalRecompute / global / baseline) whose cadence is not `perFrame` downgrades every mark drawing from it (a warning). |
| `stream.class` | string |  | one of `incremental`, `windowed`, `globalRecompute`, `global`, `baseline` | The streaming class. |
| `stream.cadence` | string \| object |  |  | `perFrame`, `onHop`, ... or a cadence descriptor object of numbers (e.g. { debounceMs: 100 }). |
| `stream.cadence.*` | number |  |  |  |
| `sort` | object | yes |  | { field \| key, order?, as? }. |
| `sort.field` | string |  |  | The sort key column. |
| `sort.key` | string |  |  | Alias of `field`. |
| `sort.order` | string |  | one of `ascending`, `descending` | ascending when omitted. |
| `sort.as` | string |  |  | When given, add this rank column instead of reordering the rows. |

References:

- `in` names a **data** entry

Example:

```json
{
  "version": "dc-manifest/1",
  "id": "ex-transform-sort",
  "data": {
    "sources": [{
        "id": "d",
        "columns": {
          "x": {
            "dtype": "f32"
          },
          "y": {
            "dtype": "f32"
          }
        }
      }]
  },
  "transforms": [{
      "id": "ranked",
      "in": "d",
      "op": "sort",
      "sort": {
        "field": "y",
        "as": "rank"
      },
      "stream": {
        "class": "globalRecompute",
        "cadence": "perFrame"
      }
    }],
  "scales": [{
      "id": "s",
      "type": "linear",
      "domain": [0, 1],
      "range": "width"
    }],
  "marks": [{
      "id": "p",
      "type": "point",
      "from": "d",
      "encoding": {
        "x": {
          "field": "x"
        },
        "y": {
          "field": "y"
        }
      }
    }]
}
```

<a id="transform.stack@1"></a>
### `transform.stack@1`

Category: **data**

Stacks `value` per series (`groupBy`), adding each row's lower and upper stacked bounds as columns (zero, normalize or wiggle baseline).

| param | type | required | constraints | doc |
|---|---|---|---|---|
| `id` | string | yes | non-empty | The transform id; its output is a dataset marks (`from`) and scales (`domainFrom.data`) name like a source. Shares one namespace with the data sources. |
| `in` | string | yes | non-empty | The input dataset: a data source or another transform, in any order (a cycle is an error). |
| `stream` | object |  |  | The streaming class + cadence (§6.1 #4). A class-3 node (globalRecompute / global / baseline) whose cadence is not `perFrame` downgrades every mark drawing from it (a warning). |
| `stream.class` | string |  | one of `incremental`, `windowed`, `globalRecompute`, `global`, `baseline` | The streaming class. |
| `stream.cadence` | string \| object |  |  | `perFrame`, `onHop`, ... or a cadence descriptor object of numbers (e.g. { debounceMs: 100 }). |
| `stream.cadence.*` | number |  |  |  |
| `stack` | object | yes |  | { value, groupBy?, offset? }. |
| `stack.value` | string | yes | non-empty | The value column. |
| `stack.groupBy` | string |  |  | The series column. |
| `stack.offset` | string |  | one of `zero`, `normalize`, `wiggle` | zero when omitted. |

References:

- `in` names a **data** entry

Example:

```json
{
  "version": "dc-manifest/1",
  "id": "ex-transform-stack",
  "data": {
    "sources": [{
        "id": "d",
        "columns": {
          "k": {
            "dtype": "cat"
          },
          "x": {
            "dtype": "f32"
          },
          "y": {
            "dtype": "f32"
          }
        }
      }]
  },
  "transforms": [{
      "id": "st",
      "in": "d",
      "op": "stack",
      "stack": {
        "value": "y",
        "groupBy": "k"
      }
    }],
  "scales": [{
      "id": "s",
      "type": "linear",
      "domain": [0, 1],
      "range": "width"
    }],
  "marks": [{
      "id": "p",
      "type": "point",
      "from": "d",
      "encoding": {
        "x": {
          "field": "x"
        },
        "y": {
          "field": "y"
        }
      }
    }]
}
```

<a id="transform.window@1"></a>
### `transform.window@1`

Category: **data**

Adds one column, `as`, aggregating `field` over a trailing window of rows (mean = SMA, ema, sum, min, max). The output is the input's columns plus `as`.

| param | type | required | constraints | doc |
|---|---|---|---|---|
| `id` | string | yes | non-empty | The transform id; its output is a dataset marks (`from`) and scales (`domainFrom.data`) name like a source. Shares one namespace with the data sources. |
| `in` | string | yes | non-empty | The input dataset: a data source or another transform, in any order (a cycle is an error). |
| `stream` | object |  |  | The streaming class + cadence (§6.1 #4). A class-3 node (globalRecompute / global / baseline) whose cadence is not `perFrame` downgrades every mark drawing from it (a warning). |
| `stream.class` | string |  | one of `incremental`, `windowed`, `globalRecompute`, `global`, `baseline` | The streaming class. |
| `stream.cadence` | string \| object |  |  | `perFrame`, `onHop`, ... or a cadence descriptor object of numbers (e.g. { debounceMs: 100 }). |
| `stream.cadence.*` | number |  |  |  |
| `window` | object | yes |  | { field, as, agg?, frame? \| window? \| period? }. |
| `window.field` | string | yes | non-empty | The input column. |
| `window.as` | string | yes | non-empty | The output column name. |
| `window.agg` | string |  | one of `mean`, `sum`, `min`, `max`, `ema` | The aggregate; mean when omitted. |
| `window.frame` | array |  | exactly 2 elements | [-N, 0]: the window is the current row and the N before it (length N+1). |
| `window.frame[]` | number |  | integer; in [-1000000, 0] |  |
| `window.window` | number |  | integer; in [1, 1000000] | The window length in rows. |
| `window.period` | number |  | integer; in [1, 1000000] | Alias of `window`. |

References:

- `in` names a **data** entry

Example:

```json
{
  "version": "dc-manifest/1",
  "id": "ex-transform-window",
  "data": {
    "sources": [{
        "id": "d",
        "columns": {
          "x": {
            "dtype": "f32"
          },
          "y": {
            "dtype": "f32"
          }
        }
      }]
  },
  "transforms": [{
      "id": "sma",
      "in": "d",
      "op": "window",
      "window": {
        "field": "y",
        "frame": [-19, 0],
        "agg": "mean",
        "as": "sma20"
      }
    }],
  "scales": [{
      "id": "s",
      "type": "linear",
      "domain": [0, 1],
      "range": "width"
    }],
  "marks": [{
      "id": "p",
      "type": "point",
      "from": "d",
      "encoding": {
        "x": {
          "field": "x"
        },
        "y": {
          "field": "y"
        }
      }
    }]
}
```
