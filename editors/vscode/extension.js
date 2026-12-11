'use strict';

const vscode = require('vscode');
const { spawn } = require('child_process');

let output;

function workspaceRoot() {
    return vscode.workspace.workspaceFolders?.[0]?.uri.fsPath;
}

function runPaxsy(command, args = []) {
    const cwd = workspaceRoot();
    if (!cwd) {
        vscode.window.showErrorMessage('Paxsy: open a project folder first.');
        return;
    }

    const executable = vscode.workspace.getConfiguration('paxsy').get('path', 'paxsy');
    output.clear();
    output.appendLine(`$ ${executable} ${[command, ...args].join(' ')}`);
    if (command === 'run' || command === 'test') output.show(true);
    const child = spawn(executable, [command, ...args], { cwd, shell: false });
    child.stdout.on('data', data => output.append(data.toString()));
    child.stderr.on('data', data => output.append(data.toString()));
    child.on('error', error => {
        output.appendLine(`Paxsy could not be started: ${error.message}`);
        output.show(true);
        vscode.window.showErrorMessage(`Paxsy: ${error.message}`);
    });
    child.on('close', code => {
        output.appendLine(`Process finished with exit code ${code ?? 'unknown'}.`);
        if (code !== 0) output.show(true);
        else vscode.window.setStatusBarMessage(`Paxsy ${command}: OK`, 2500);
    });
}

function activate(context) {
    output = vscode.window.createOutputChannel('Paxsy');
    context.subscriptions.push(output);

    const commands = [
        ['paxsy.check', () => runPaxsy('check')],
        ['paxsy.build', () => runPaxsy('build')],
        ['paxsy.run', () => runPaxsy('run')],
        ['paxsy.test', () => runPaxsy('test')],
        ['paxsy.clippy', () => runPaxsy('clippy')],
        ['paxsy.format', () => runPaxsy('fmt')],
        ['paxsy.clean', () => runPaxsy('clean')]
    ];
    for (const [name, callback] of commands) {
        context.subscriptions.push(vscode.commands.registerCommand(name, callback));
    }

    context.subscriptions.push(vscode.workspace.onDidSaveTextDocument(document => {
        const config = vscode.workspace.getConfiguration('paxsy');
        if (document.languageId === 'paxsy' && config.get('checkOnSave', true)) {
            runPaxsy('check');
        }
    }));
}

function deactivate() {}

module.exports = { activate, deactivate };
