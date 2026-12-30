// The G extension: starts the language server (tools/gx lsp) for .gx files.
'use strict';
const fs = require('fs');
const path = require('path');
const vscode = require('vscode');
const { LanguageClient } = require('vscode-languageclient/node');

let client;

// gx.serverPath (a gx; lsp is appended), else tools/gx lsp in a workspace folder (a checkout), else gx lsp on PATH
function serverCommand(config) {
	const configured = config.get('serverPath');
	if (configured) {
		return { command: configured, args: ['lsp'] };
	}
	for (const folder of vscode.workspace.workspaceFolders || []) {
		const candidate = path.join(folder.uri.fsPath, 'tools', 'gx');
		if (fs.existsSync(candidate)) {
			return { command: candidate, args: ['lsp'] };
		}
	}
	return { command: 'gx', args: ['lsp'] };
}

function activate(context) {
	const config = vscode.workspace.getConfiguration('gx');
	const env = Object.assign({}, process.env);
	if (config.get('compilerPath')) {
		env.GXC = config.get('compilerPath');
	}
	const server = Object.assign(serverCommand(config), { options: { env } });
	client = new LanguageClient('gx', 'G', server, {
		documentSelector: [{ scheme: 'file', language: 'gx' }],
	});
	client.start();
	context.subscriptions.push({ dispose: () => client && client.stop() });
}

function deactivate() {
	return client ? client.stop() : undefined;
}

module.exports = { activate, deactivate };
