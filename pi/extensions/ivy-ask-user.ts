/**
 * Ivy Ask User — lets Pamela ask the user clarifying questions, choices, or
 * confirmations directly inside the chat UI (or TUI) via `ctx.ui`.
 */

import { Type } from "@earendil-works/pi-ai";
import { defineTool, type ExtensionAPI } from "@earendil-works/pi-coding-agent";

const askUserTool = defineTool({
	name: "ask_user",
	label: "Ask User",
	description:
		"Ask the user a question when you need clarification, confirmation, or a choice before proceeding. Use type='select' with options for multiple choice, type='confirm' for yes/no, or type='input' for free text.",
	parameters: Type.Object({
		question: Type.String({ description: "Clear, concise question for the user." }),
		type: Type.Optional(
			Type.Union([Type.Literal("input"), Type.Literal("select"), Type.Literal("confirm")], {
				description: "Dialog style (defaults to 'select' if options are provided, else 'input').",
			}),
		),
		options: Type.Optional(
			Type.Array(Type.String(), {
				description: "Choices to present when asking a multiple-choice question.",
			}),
		),
		placeholder: Type.Optional(
			Type.String({ description: "Optional placeholder text for free-text input." }),
		),
	}),

	async execute(_toolCallId, params, _signal, _onUpdate, ctx) {
		if (!ctx.hasUI) {
			return {
				content: [
					{
						type: "text",
						text: "Interactive UI is not available in this session. Ask the user in your text reply instead.",
					},
				],
				details: { cancelled: true, reason: "no_ui" },
			};
		}

		const hasOptions = Array.isArray(params.options) && params.options.length > 0;
		const mode = params.type ?? (hasOptions ? "select" : "input");

		if (mode === "confirm") {
			const confirmed = await ctx.ui.confirm(params.question, "");
			return {
				content: [{ type: "text", text: confirmed ? "Yes (confirmed)" : "No (declined)" }],
				details: { mode, confirmed },
			};
		}

		if (mode === "select" && hasOptions) {
			const choice = await ctx.ui.select(params.question, params.options!);
			if (choice === undefined) {
				return {
					content: [{ type: "text", text: "User cancelled the selection." }],
					details: { mode, cancelled: true },
				};
			}
			return {
				content: [{ type: "text", text: choice }],
				details: { mode, value: choice },
			};
		}

		const answer = await ctx.ui.input(params.question, params.placeholder);
		if (answer === undefined) {
			return {
				content: [{ type: "text", text: "User cancelled the question." }],
				details: { mode: "input", cancelled: true },
			};
		}
		return {
			content: [{ type: "text", text: answer }],
			details: { mode: "input", value: answer },
		};
	},
});

export default function (pi: ExtensionAPI) {
	pi.registerTool(askUserTool);
}
