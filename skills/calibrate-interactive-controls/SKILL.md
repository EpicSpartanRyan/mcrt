---
name: calibrate-interactive-controls
description: Calibrate sliders and filter controls against measured data on a real input before shipping them.
---

# Calibrate Interactive Controls Against Measured Data

## Measure the real distribution first

- Measure each control on the real input the user will use, and record the worst observed effect for every indicator before you set any limit.

- Run the full set of options through the control on that input, and keep the per indicator counts so a later change can be checked against the same numbers.

- Treat a synthetic test as a smoke test only, and do not use it to set a range or a default.

## Set the range from the measurement

- Set each slider maximum at or just above the worst effect you measured, so the maximum can actually reach a case that exists in the data.

- Lower a maximum that sits far above the worst observed effect, because a maximum no option can reach makes the top of the slider dead.

- Recalculate the range when the input changes, because a range fitted to one image or data set does not carry to the next one.

## Set the direction to match the expectation

- Make moving a slider to the right stricter and more aggressive for every filter, and moving it to the left more permissive, unless the user states the opposite.

- Check the direction by moving each slider to both ends on real data and counting the effect at each end before you hand the control over.

- Fix an inverted slider before you ship it, and do not ask the user to read the labels the other way round.

## Choose defaults that do real work

- Pick each default from the measured distribution so it affects a non trivial share of the options, and record how many options it affects on the real input.

- Leave a default at the permissive end only when the user asks for no filtering by default, and say so when you hand it over.

- Adjust a default that kills nothing or kills nearly everything, and recheck the total effect after the change.

## Verify the shipped control, not the code

- Test the shipped control at its minimum, its default and its maximum on real data, and report the effect at each point instead of claiming the filter works from code alone.

- Say plainly when you could only verify at code level, and do not call the control done until the user or a real input test confirms it.

- Re-measure after every calibration change, because a range fix can expose a direction error and a direction fix can expose a weak default.

## Available connectors

- Use `muse.connector_search` to find other connectors and `muse.skill_search` to find related skills.

- If nothing here fits, look on the web for a maintained API or MCP server and set it up with [Custom Connectors and MCPs](/opt/muse/skills/custom-connector-setup/SKILL.md), or build a custom connector.

## Alternatives for better results

- Ask the user for the real image or data set before you calibrate, when no representative input is in hand.

- Offer a small set of named presets when a slider cannot be calibrated cleanly, and calibrate each preset the same way.

- Remove a control that no measured value can move, instead of leaving a slider that changes nothing.
