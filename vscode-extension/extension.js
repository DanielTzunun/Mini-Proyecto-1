const vscode = require("vscode");
const path = require("path");
const { spawn } = require("child_process");

let server;
let output;
let diagnostics;
let inputBuffer = Buffer.alloc(0);
let nextId = 1;
const pending = new Map();

function send(message) {
  const body = Buffer.from(JSON.stringify(message), "utf8");
  server.stdin.write(
    Buffer.concat([
      Buffer.from(`Content-Length: ${body.length}\r\n\r\n`, "ascii"),
      body,
    ]),
  );
}

function request(method, params) {
  const id = nextId++;
  return new Promise((resolve, reject) => {
    pending.set(id, { resolve, reject });
    send({ jsonrpc: "2.0", id, method, params });
  });
}

function notify(method, params) {
  send({ jsonrpc: "2.0", method, params });
}

function handleMessage(message) {
  if (message.id !== undefined && pending.has(message.id)) {
    const handlers = pending.get(message.id);
    pending.delete(message.id);
    if (message.error) handlers.reject(new Error(message.error.message));
    else handlers.resolve(message.result);
    return;
  }
  if (message.method === "textDocument/publishDiagnostics") {
    const uri = vscode.Uri.parse(message.params.uri);
    diagnostics.set(uri, message.params.diagnostics.map((item) => new vscode.Diagnostic(
      new vscode.Range(
        item.range.start.line,
        item.range.start.character,
        item.range.end.line,
        item.range.end.character,
      ),
      item.message,
      item.severity === 2
        ? vscode.DiagnosticSeverity.Warning
        : vscode.DiagnosticSeverity.Error,
    )));
  }
}

function receive(chunk) {
  inputBuffer = Buffer.concat([inputBuffer, chunk]);
  while (true) {
    const separator = inputBuffer.indexOf("\r\n\r\n");
    if (separator < 0) return;
    const headers = inputBuffer.subarray(0, separator).toString("ascii");
    const match = headers.match(/Content-Length:\s*(\d+)/i);
    if (!match) {
      output.appendLine("El servidor LSP envio una cabecera invalida.");
      return;
    }
    const length = Number(match[1]);
    const bodyStart = separator + 4;
    if (inputBuffer.length < bodyStart + length) return;
    const body = inputBuffer.subarray(bodyStart, bodyStart + length);
    inputBuffer = inputBuffer.subarray(bodyStart + length);
    handleMessage(JSON.parse(body.toString("utf8")));
  }
}

async function activate(context) {
  output = vscode.window.createOutputChannel("Nova LSP");
  diagnostics = vscode.languages.createDiagnosticCollection("nova");
  const folder = vscode.workspace.workspaceFolders?.[0];
  if (!folder) {
    vscode.window.showErrorMessage("Abre la carpeta del compilador Nova antes de usar su LSP.");
    return;
  }

  const config = vscode.workspace.getConfiguration("nova");
  const configuredCompiler = config.get("compilerPath", "nova");
  const compiler = path.isAbsolute(configuredCompiler)
    ? configuredCompiler
    : path.join(folder.uri.fsPath, configuredCompiler);
  server = spawn(compiler, ["--lsp"], { stdio: ["pipe", "pipe", "pipe"] });
  server.stdout.on("data", receive);
  server.stderr.on("data", (chunk) => output.append(chunk.toString()));
  server.on("error", (error) => {
    output.appendLine(`No se pudo iniciar Nova LSP: ${error.message}`);
    vscode.window.showErrorMessage("No se pudo iniciar Nova LSP. Revisa la salida 'Nova LSP'.");
  });
  server.on("exit", (code) => {
    if (code !== 0 && code !== null) output.appendLine(`Nova LSP termino con codigo ${code}.`);
    for (const handlers of pending.values()) handlers.reject(new Error("Nova LSP se cerro."));
    pending.clear();
  });

  const result = await request("initialize", {
    processId: process.pid,
    rootUri: folder.uri.toString(),
    capabilities: {},
  });
  notify("initialized", {});
  output.appendLine(`Conectado a ${result.serverInfo.name}. Compilador: ${compiler}`);

  const selector = { language: "nova", scheme: "file" };
  const open = (document) => {
    if (document.languageId !== "nova") return;
    notify("textDocument/didOpen", {
      textDocument: {
        uri: document.uri.toString(),
        languageId: "nova",
        version: document.version,
        text: document.getText(),
      },
    });
  };
  const change = (event) => {
    const document = event.document;
    if (document.languageId !== "nova") return;
    notify("textDocument/didChange", {
      textDocument: { uri: document.uri.toString(), version: document.version },
      contentChanges: [{ text: document.getText() }],
    });
  };
  const close = (document) => {
    if (document.languageId !== "nova") return;
    notify("textDocument/didClose", { textDocument: { uri: document.uri.toString() } });
  };
  vscode.workspace.textDocuments.forEach(open);

  context.subscriptions.push(
    output,
    diagnostics,
    vscode.workspace.onDidOpenTextDocument(open),
    vscode.workspace.onDidChangeTextDocument(change),
    vscode.workspace.onDidCloseTextDocument(close),
    vscode.languages.registerCompletionItemProvider(selector, {
      async provideCompletionItems(document, position) {
        const items = await request("textDocument/completion", {
          textDocument: { uri: document.uri.toString() },
          position: { line: position.line, character: position.character },
        });
        return items.map((item) => {
          const completion = new vscode.CompletionItem(
            item.label,
            vscode.CompletionItemKind.Keyword,
          );
          completion.detail = item.detail;
          return completion;
        });
      },
    }),
  );
}

async function deactivate() {
  if (!server || server.exitCode !== null) return;
  try {
    await request("shutdown", null);
  } catch (error) {
    output.appendLine(`No se pudo cerrar Nova LSP correctamente: ${error.message}`);
  }
  notify("exit", {});
  server.kill();
}

module.exports = { activate, deactivate };
