# Isolated regression samples

`pf_selftest` generates one serializable `.pforge` project per defect under:

```text
build/regression_samples/projects/
```

Each project is saved, loaded from disk, and exercised independently. Every case
has its own log:

```text
build/regression_samples/logs/<case>.log
```

The suite clears only its generated `logs/` and `projects/` directories at the
start of a run. A failing case does not stop the remaining cases. Logs include
the bug description, profile level, wall time, audio-region count/sample
count/time, per-node evaluation time and status, and case-specific measurements.

The samples use parameter matrices where the bug is a class of layouts or rates;
each case still asserts one invariant. No case derives special behaviour from a
fixture path.

| Sample | Single invariant |
| --- | --- |
| `dynamics_unconnected_input` | An unconnected Dynamics Audio input is silence |
| `band_unconnected_analysis` | An unconnected Frequency Band cannot read project analysis |
| `shader_unconnected_audio` | A Shader without an Analysis edge cannot read audio |
| `shader_texture_order` | An unrelated Spectrum cannot leak its analysis texture into a Shader |
| `spectrum_analysis_motion` | A processed Analysis drives different Spectrum frames as its spectrum changes |
| `shader_comment_ports` | Tokens in shader comments cannot fabricate graph ports |
| `shader_uniform_spacing` | Whitespace-qualified `uUser [ n ]` slots still produce ports |
| `shader_string_literals` | Tokens inside shader string literals cannot fabricate graph ports |
| `shader_link_remap` | Shader links survive port reordering by uniform name |
| `shader_port_metadata` | Shader comments define port order, names, types, Scalar ranges, defaults and persisted controls |
| `shader_metadata_fallback` | Malformed Shader metadata safely falls back to legacy source-derived names |
| `shader_legacy_port_schema` | Version 2 Shader link indexes migrate to metadata bindings by identity |
| `morph_mask_render` | Morph Mask persists point/tangent geometry, exposes numeric modulation ports, renders its default star with two-pass blur, and filters collinear spurs/shared-vertex pinches |
| `morph_mask_self_intersection` | Crossing Morph Mask borders use even-odd coverage without missing fill regions |
| `audio_end_padding` | An audio-rate window past source EOF is silent and full length |
| `export_state_isolation` | Preview DSP state cannot change processed export samples |
| `audio_progress_units` | Audio pre-pass progress is measured and labelled in samples per second |
| `bounded_audio_padding` | Audio padding has an explicit output duration instead of an unbounded ffmpeg queue |
| `failed_export_isolation` | Cancellation/failure cannot mutate the editor graph |
| `partial_source_seek` | Partial Source exports include `startTime` in the audio seek |
| `multichannel_monitor` | Processed monitor channel inference follows its upstream source |
| `persistent_feedback_reset` | Feedback textures cannot cross a project boundary |
| `stale_audio_features` | Audio feature uniforms clear when Analysis disappears |
| `ffmpeg_final_exit` | A late ffmpeg failure is reported and partial output is removed |
| `same_frame_evaluation` | Stateful graph work runs once for one unchanged project frame |
| `channel_matrix` | ADC/DAC bridges preserve 1, 2, 6 and 8-channel layouts |
| `sample_rate_frame_rate_matrix` | Frame windows work across 8–192 kHz and 23.976–120 fps |
| `audio_decode_channels` | Import preserves 1–8 source channels instead of forcing stereo |
| `decoded_audio_budget` | The import guard limits decoded PCM bytes, not compressed bytes |
| `async_load_replacement` | Replacing an in-flight load does not join the old decoder |
| `same_rate_adc_domains` | Independent ADC/DAC components are scheduled separately |
| `dac_without_audio_dependency` | A synthesised DAC cannot inherit project-media duration through an invisible edge |
| `chained_audio_domains` | A frame-rate processor between two ADC domains runs in topological order |
| `processed_end_padding` | Processed exports remain full length and zero-fill after EOF |
| `fractional_export_window` | Fractional trim/start/end values map to one consistent frame range |
| `video_pass_audio_reuse` | The video pass skips audio-only ADC/DAC regions already rendered |
| `timeline_waveform_duration` | Manual project duration zooms the audio overview and leaves post-audio silence |
| `node_spawn_zoom` | New blocks remain inside the visible canvas at high pan/zoom |
| `saved_media_metadata` | Opening a project refreshes stale media fields from the file |
| `direct_preview_clock` | Direct-source preview derives playhead time from the audio clock |
| `failed_import_rollback` | A failed decode leaves the current project media untouched |
| `analysis_after_audio_end` | Analysis becomes silence when a fixed-length video outlives its audio |
| `automation_easing_roundtrip` | Every curve easing family/mode survives evaluation and project save/load |
| `automation_loop_phase` | Loop publishes the normalized phase consumed by the Inspector playhead |
| `automation_curve_normalization` | Hand-edited keys are sorted and their time, value and easing are bounded |
| `trigger_alias_edge` | Trigger mixes with Scalar and fires only on the defined rising threshold |
| `ringbuffer_triggers` | Ringbuffer Clean and Reset Phase act once on their trigger edges |
| `modulo_counter_state` | Modulo Counter retains, wraps, normalizes and resets its integer state |
| `filter_impulse_trigger` | Filter Impulse adds exactly one sample of +1 |
| `trigger_outputs` | Guard and Beat Pulse emit the correct Trigger values and reset cleanly |
| `amount_vca_semantics` | Amount is dry/wet mix, Gain is dB, Curve blends cbrt, and step 1 quantizes to {-1, 0, 1} |
| `amount_vca_migration` | Version 1 Amount / VCA parameters migrate to version 2 semantics |
| `adc_dac_live_rewire` | ADC/DAC graph edits change the monitor route without requiring stop/play |
| `pure_function` | Typed component lanes, pair lifecycle, acyclic boundaries, project round trip and audio-rate Scalar flow stay consistent |

The main self test still exercises editor-only lifecycle behaviour that cannot be
serialized as a graph, including Self Reference invalidation, transport ownership,
and monitor routing.
