---
name: measure-before-claiming
description: Measure on the real input and test the leading theory with a discriminating check before quoting a number, prescribing a fix or handing over a command.
---

# Measure Before Quoting Numbers and Prescribing Fixes

## Measure before you quote a number

- Run the real measurement on the real corpus or data set before you answer a question about tokens, time, counts or percentages, and record the corpus size, the method and the result.

- Present a number only with its measurement behind it, and name the corpus and the method in the same answer.

- Say the word estimate when you have not measured, and say how the user can measure it instead of giving the estimate as the answer.

- Answer with the verdict first and the measured numbers second when the user asks for a short direct answer, and keep estimates out of that short answer.

- When a user corrects an estimate, remeasure on the real input and replace the estimate with the measured value, and say plainly that the earlier estimate was wrong.

## Test the theory before you prescribe the fix

- List the candidate causes before you pick one, and name the check that separates them.

- Run the discriminating check before you prescribe a fix, such as listing line endings for a phantom change, checking whether the process is still alive for a refused connection, or checking the listening port before blaming the configuration.

- Treat your first theory as a hypothesis until the check confirms it, and say so when you hand over the diagnosis.

- When a check disproves the first theory, drop that theory at once and follow what the check showed instead of patching the first fix.

- After one guessed fix fails, stop guessing and run a diagnostic before you write the next fix.

## Verify command syntax before you hand it over

- Run the tool help or a dry run live before you give an install or setup command, and quote the exact flags the tool accepts.

- Check the command against the tool version the user will run, because a flag from memory or from another version can fail even when the tool name is right.

- When you cannot run the tool live, say the command is unverified and give the help command to check first instead of presenting the syntax as settled.

- After a user reports a command error, read the error text for the correct subcommand or flag and replace the whole command with the verified form, not a nearby guess.

- Verify the install landed where the user expects it to land before you report success.

## Present what you verified and what is still open

- Report the measured value, the check you ran and the result of that check, instead of claiming a fix works from code alone.

- Say plainly when you could only verify at code level, and do not call the work done until a real input test confirms it.

- Keep a workaround labeled as a workaround, and name the condition that would confirm or replace it.

## Available connectors

- Use `muse.connector_search` to find other connectors and `muse.skill_search` to find related skills.

- If nothing here fits, look on the web for a maintained API or MCP server and set it up with [Custom Connectors and MCPs](/opt/muse/skills/custom-connector-setup/SKILL.md), or build a custom connector.

## Alternatives for better results

- Ask the user for the real corpus or data set before you quote a number, when no representative input is in hand.

- Offer to run a small measurement script on the real input and report its output, instead of reasoning about the number from memory.

- Revert to the last confirmed value instead of stacking another estimate on a value the user already corrected.
