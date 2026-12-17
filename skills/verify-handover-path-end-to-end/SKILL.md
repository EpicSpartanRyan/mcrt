---
name: verify-handover-path-end-to-end
description: Exercise the exact build/run/CI path before handover, including smoke tests, memory estimates and metric sanity checks.
---

# Verify the Handover Path End to End

## Derive the scope from the manifest

- Read the project manifest, lockfile or source registry to list what is in scope, instead of working from memory of what was added recently.

- Reconcile that list against the work you are about to hand over and name anything already present that your plan omitted.

- Treat a scope list the user has to correct as a verification failure and recheck the rest of the handover against the manifest.

## Run the checks CI will run

- Run the full CI equivalent command set locally, including lint and format checks over every file they scan, and read the exit code of each one.

- Never call a lint or format warning harmless, pre-existing or unrelated until that full command has passed or you have shown the same failure on the untouched base.

- Report a check you could not run as unverified instead of folding it into a general claim that the work is clean.

## Prove new dependencies and data sources

- Install every new dependency and commit the updated manifest and lockfile in the same change that imports it, then run the project install and start commands from a clean state so a missing package never first breaks on the user machine after a pull.

- Add a committed smoke test for every new runtime dependency before handover, exercising the exact entry points and options the project will use.

- Treat ad hoc probing in a REPL or one off script as exploration only, because it leaves nothing behind to catch the next breakage.

- Verify that every data or documentation source stages a non-zero number of files, and check the file extensions actually present against the extensions the stager accepts.

- Fail the handover on a source that stages zero files instead of letting it pass as an empty success.

## Exercise the exact path the user will run

- Run the precise task, command or selector you are handing over, not a nearby equivalent that skips its argument parsing.

- Test selector style inputs with the first, a middle and the last valid value, plus one invalid value, and confirm each behaves as the help text promises.

- Run a failure followed by a success and confirm the summary, status file and reported counts reflect only the latest run, with no stale failure text left behind.

- State in the handover what you verified end to end, what remains unverified, and the exact check that would close each gap.

- Ask before pushing a purely cosmetic follow up change, so the user is not reviewing unrequested commits alongside the fix.

## Run visual and animation changes, do not read them

- Treat verification by reading code, with CI as the judge, as no verification for a visual change. Run the page or component, open it, and look at the rendered result before claiming a layout, icon or animation change works.

- Check the browser and dev server console on the exact pages changed, including after scrolling, reloading and navigating away and back, and fix uncaught errors such as a scroll or animation hook bound to a ref that no longer mounts instead of leaving them for the user to spot in logs.

- Exercise every interactive state the change promises, including hover, focus, active and toggled states on the whole control and not only its icon. Check controlled toggle components separately, because hover handlers often skip them, and check animation duration and scale so the effect is plainly visible rather than technically playing.

- Source animation and icon assets from a real catalog with a usable license and record the source and credit. Never hand invent an animation asset when a catalog asset was asked for, and when no exact asset exists say so and name the substitute instead of fabricating one.

- Compare a new icon or asset against its neighbors at the rendered size for stroke, fill, padding and alignment, so one mismatched glyph does not ship beside a consistent set.

- Run a syntax, type or build check after every edit, however small. Removing a cursor, prop or element can break the surrounding markup, and a one line visual tweak still needs the compiler or dev server to load the page cleanly before handover.

## Check scale, memory and parallelism before a user run experiment

- Estimate peak memory from the actual tensor or array shapes before handing over a script the user will run, multiplying batch, positions, vocabulary or feature width and bytes per value, and keep the estimate well inside the target machine RAM and VRAM.

- Run the script at a small scale that still exercises every stage, including checkpoint save and load, rendering or export, and any optional dependency import, in an environment where that dependency may already be missing or the virtual environment may already exist.

- Check whether data loading, sampling or preprocessing is single process while a sibling script already parallelizes the same work, and parallelize or state the expected wall time before the user starts a long run.

- Reuse saved checkpoints and intermediate results on reruns after a fix, so a corrected comparison does not retrain or recompute work that did not change.

- Profile by stage before optimizing a slow path, and verify the optimized version on the same input and metric before claiming it is faster, because a larger batch can saturate memory and make it slower.

## Sanity check the numbers the script will report

- Label every reported latency as total or incremental, with the same denominator for every row being compared, so an added stage is never read as the whole pipeline time.

- Compare each reported metric against the known baseline for that method and flag an order of magnitude change or a collapsed metric such as recall near zero as a likely integration bug before presenting it as a result.

- Check that an added prefill, cache or shortcut cannot mark the empty or default class as known in a way that blocks the main model from acting, and test that guardrail on a small case.

- State the train and test sizes, the exact task name and the expected runtime and memory in the handover, matching the sizes the user last set.

## Available connectors

- Use `muse.connector_search` to find other connectors and `muse.skill_search` to find related skills.

- If nothing here fits, look on the web for a maintained API or MCP server and set it up with [Custom Connectors and MCPs](/opt/muse/skills/custom-connector-setup/SKILL.md), or build a custom connector.

## Alternatives for better results

- Wire the CI equivalent checks and the dependency smoke tests into the project task runner so the verified path is one command the user can rerun.

- Keep a small fixture source with an unusual file extension in the test data so staging gaps surface in tests instead of on the user machine.
