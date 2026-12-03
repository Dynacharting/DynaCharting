/* packages/dc-wasm/src/index.ts — ENC-506 (P6.5)
 *
 * Public surface of @repo/dc-wasm. MIRRORS @repo/engine-host's index.ts exactly
 * (the EngineHost class + the same types + PIPELINES) so customer-layer (ENC-507)
 * can swap the import path with no other change. The extra dc-wasm-only exports
 * (EngineHostOptions, pickAsync via the class, the WASM loader) are additive and
 * do not conflict with the engine-host surface.
 */

export { EngineHost, TextureFormat, fetchFont, parseDiagnosticKeyedState } from "./EngineHost";
export type {
  EngineHostHudSink,
  EngineStats,
  PickResult,
  TransformParams,
  EngineHostOptions,
  ControlRejection,
  ManifestOp,
  ManifestOutcome,
  RegionRequest,
  RegionRequestIds,
  KeyRange,
  BatchExtent,
  DiagnosticKeyedState,
  DiagnosticKeyedSource,
} from "./EngineHost";

// ENC-778 (Canvas & Tabs Redesign): capture the current framebuffer as a
// downscaled PNG data URL for the saved-view gallery (ADR-0003). The method
// lives on EngineHost; this free function matches the SPEC's
// `captureThumbnail(host, w, h)` call shape. The pure pixel helpers are exported
// too (flip/downscale/encode) for reuse and testing.
import { EngineHost as _EngineHost } from "./EngineHost";
export function captureThumbnail(
  host: _EngineHost,
  w?: number,
  h?: number,
): string {
  return host.captureThumbnail(w, h);
}
export {
  flipRowsRGBA,
  downscaleBoxRGBA,
  framebufferToThumbnailDataURL,
  DEFAULT_THUMB_W,
  DEFAULT_THUMB_H,
} from "./thumbnail";
export type {
  RgbaBytes,
  ThumbnailCanvas,
  ThumbnailCanvasFactory,
} from "./thumbnail";

export { PIPELINES } from "./pipelines";
export type {
  PipelineId,
  PipelineSpec,
  AttrSpec,
  AttrType,
  UniformType,
} from "./pipelines";

// ENC-699 (G4): framework-agnostic chart scale/axis/tick/grid math (pure fns).
export {
  scale,
  niceTicks,
  indexTicks,
  fitAxis,
  fitTransform,
  composeTransform,
  horizontalGridSegments,
  verticalGridSegments,
  gridSegments,
  padRange,
  CLIP_RANGE,
} from "./chart/scale";
export type { Range, Transform1D, Transform2D, Scale } from "./chart/scale";
// ENC-1252 (chart-quality-bar D7): streaming per-axis domain over the real
// dataplane record stream — the client-side mirror of embassy's RangeTracker.
export { DomainTracker, applyDomainPolicy, RECORD_LAYOUTS } from "./chart/domain";
export type {
  RecordLayout,
  DomainSource,
  DomainPolicy,
  ObservedDomain,
} from "./chart/domain";
// ENC-1254 (chart-quality-bar D1 tier 1): time-domain tick formatting — the step
// ladder, the label grammar, D1's tier-1 `parsesAsTimestamp` predicate, the
// D12-derived decimal rule, and the measured recordIndex→instant basis.
export {
  TIME_STEPS,
  chooseTimeStep,
  timeTicks,
  timeLabelStyle,
  formatTimeTick,
  TIME_LABEL_STYLES,
  parsesAsTimestamp,
  classifyTimestampLabel,
  decimalsForStep,
  decimalsForTicks,
  MAX_DERIVED_DECIMALS,
  indexToTime,
  timeToIndex,
  timeDomainFor,
  IndexTimeTracker,
  timeBasisFromWire,
  transmittedBasisFromSceneInit,
  isSceneInitFrame,
} from "./chart/time";
export type {
  TimeUnit,
  TimeStep,
  TimeZoneMode,
  TimeTick,
  TimeTickSet,
  TimeTicksOptions,
  TimeLabelStyle,
  TimestampLabelKind,
  TimestampEvidence,
  TimeBasis,
  TimeBasisSource,
  IndexTimeSource,
  RefusedIndexTimeSource,
  WireTimeBasis,
} from "./chart/time";
// Client-builder helpers (ENC-700): id allocator over the unified namespace.
export { createIdAllocator } from "./chart/ids";
export type { IdAllocator, ResourceKind } from "./chart/ids";

// ENC-634 (D4): the interaction layer's browser entry point — a pointer/keyboard
// event surface + the JS-side SignalStore it routes into. `EngineHost.attachInteraction()`
// is the primary entry; these exports let ENC-639 (shared store / linked brushing)
// and ENC-640 (per-instance pick/hover/brush) build directly on the surface.
export { EventSurface } from "./interaction/EventSurface";
export { canvasLayoutBox, type LayoutBox } from "./interaction/layoutBox";
export type {
  PickEngine,
  ListenTarget,
  DataSpaceMapper,
  SelectionModeName,
  BrushModeName,
  EventSurfaceOptions,
} from "./interaction/EventSurface";
export {
  SignalStore,
  emptyPoint,
  emptyInterval,
  emptyMulti,
  emptyBrush,
  inactiveHover,
  identityCamera,
  zeroClock,
} from "./interaction/SignalStore";
export type {
  MaybeId,
  SignalValue,
  SignalListener,
  PointSelection,
  IntervalSelection,
  MultiSelection,
  BrushRect,
  HoverState,
  CameraState,
  TransitionClock,
} from "./interaction/SignalStore";

// ENC-639 (F2): linked-brushing demo — two views share ONE SignalStore so a brush
// in view A live-filters view B. Built directly on ENC-634's attachInteraction +
// SignalStore (the shared-store pattern the SignalStore module note prescribes).
export { LinkedBrushingDemo } from "./interaction/LinkedBrushingDemo";
export type {
  LinkableView,
  FilterListener,
  LinkedBrushingConfig,
} from "./interaction/LinkedBrushingDemo";

// ENC-640 (G1): the end-to-end interaction PROOF on an instanced view —
// click drill-down + hover tooltip + brush-to-filter + smooth enter/exit/update
// transitions, composed over the ENC-634 EventSurface/SignalStore and a TS mirror
// of the Phase-E transition stack (FrameClock/AnimationController/InstanceTransition).
export { InteractionProof } from "./interaction/InteractionProof";
export type {
  InstanceDatum,
  InstancedView,
  TooltipInfo,
  InstanceVisualState,
  InteractionProofOptions,
  AttachedProof,
} from "./interaction/InteractionProof";
export { TransitionController, ease } from "./interaction/Transitions";
export type {
  TransitionPhase,
  TransitionOptions,
  EasingName,
} from "./interaction/Transitions";

// dc-wasm-specific: the WASM loader + module types (for advanced/test wiring).
export { loadDcEngineHost } from "./wasm";
export type {
  DcEngineHostModule,
  DcEngineHostInstance,
  DcEngineHostFactory,
  DcControlResult,
  DcEngineStatsRaw,
  DcRegionResult,
  DcRegionNamedResult,
} from "./wasm";

// ENC-715: GPU text (textSDF@1) authoring helper — wraps the core SDF glyph-atlas
// text path (loadFont + setTextGeometry) so labels render on the GPU (and export
// to PNG) instead of as a DOM overlay. See EngineHost.loadFont/setTextGeometry.
export {
  drawText,
  planTextDraw,
  clipXToPx,
  clipYToPx,
  pxToClipX,
  pxToClipY,
} from "./chart/text";
export type {
  TextDrawSpec,
  TextStep,
  TextPlan,
  TextHandle,
  TextTarget,
} from "./chart/text";

// ENC-1253 (chart-quality-bar D7, D1 tier 1, §1.3): THE ENGINE DRAWS ITS OWN
// AXIS. Gridlines, tick marks and the spine as `lineAA@1` clip-space geometry,
// tick labels as `textSDF@1` glyph runs, all in the SAME raster as the data —
// not an HTML/SVG overlay. `planAxis` is pure; `EngineAxis` drives a live host;
// `checkTier1Labels` is D1's tier-1 label row without a raster; and
// `axisSceneFragment` dumps what was drawn in the tier scorer's vocabulary.
export {
  AXIS_DEFAULTS,
  EngineAxis,
  axisSceneFragment,
  boxesOverlap,
  checkTier1Labels,
  createHostMeasurer,
  encodeUpdateRecord,
  fontSizeForPx,
  labelBoxPx,
  planAxis,
  textXScale,
} from "./chart/axis";
export type {
  AxisTick,
  AxisSide,
  AxisSideSpec,
  AxisSpec,
  AxisLabel,
  AxisGridLine,
  AxisPlan,
  AxisTarget,
  AxisTextMeasurer,
  AxisInkRole,
  AxisSceneFragment,
  TextMetrics,
  Tier1LabelVerdict,
} from "./chart/axis";

// ENC-1253 (SPEC D1 tier 3, D4): the axis furniture's colours, TRANSCRIBED from
// `dc::Theme` rather than invented — `theme.test.ts` parses the C++ and fails if
// the two drift. Also D11's contrast bands, as a function instead of as prose.
export {
  AXIS_THEMES,
  CANVAS_CLEAR_BLACK,
  D11_BANDS,
  axisThemeByName,
  bloombergAxisTheme,
  checkD11AxisBands,
  contrastRatio,
  darkAxisTheme,
  defaultAxisTheme,
  gridRgba,
  lightAxisTheme,
  midnightAxisTheme,
  neonAxisTheme,
  pastelAxisTheme,
  relativeLuminance,
  rgba,
} from "./chart/theme";
export type { AxisTheme, Rgba4, D11Verdict } from "./chart/theme";

// ENC-703 (G2): client-side scene/chart builder over applyControl. Encapsulates
// the per-element create→bind→attach→style→data command sequence + id mgmt.
export { SceneBuilder, encodeAppendRecord } from "./chart/SceneBuilder";
export type {
  SceneTarget,
  PaneHandle,
  LayerHandle,
  TransformHandle,
  DrawHandle,
  PaneOptions,
  LayerOptions,
  TransformParams as SceneTransformParams,
  Rgba,
  LineStyle,
  RectStyle,
  CandleStyle,
  Candle,
  Rect,
} from "./chart/SceneBuilder";

// ENC-1256 (chart-quality-bar D1 tier 2): THE PLOT BOX — the clip-space
// rectangle the measured domain is fitted into, and the gutters reserved for
// the axis furniture ENC-1253 draws. The output side of ENC-1252's domain.
export {
  DEFAULT_PLOT_INSETS,
  FULL_CLIP_REGION,
  TIER2_FRAMING_BOUNDS,
  PlotBoxError,
  plotBox,
  tryPlotBox,
  gutters,
  paneRegionFor,
  pxSpanToClipX,
  pxSpanToClipY,
  clipSpanToPxX,
  clipSpanToPxY,
  fitToPlotBox,
  framingMetrics,
  checkTier2Framing,
  frameSeries,
  fitRegionToBox,
} from "./chart/plotbox";
export type {
  CanvasSize,
  PlotInsets,
  PlotBox,
  PlotBoxRefusal,
  PlotBoxResolution,
  PlotGutters,
  PaneRegion,
  FitPolicy,
  FramingMetrics,
  Tier2Verdict,
  FramedSeries,
} from "./chart/plotbox";
