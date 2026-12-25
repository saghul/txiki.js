import path from 'tjs:path';


export function helper(name) {
    return path.join(import.meta.dirname, name);
}

export async function runTjs(args, { stdin } = {}) {
    const proc = tjs.spawn([ tjs.exePath, ...args ], {
        stdin: stdin === undefined ? 'ignore' : 'pipe',
        stdout: 'pipe',
        stderr: 'pipe',
    });

    if (stdin !== undefined) {
        const writer = proc.stdin.getWriter();

        await writer.write(new TextEncoder().encode(stdin));
        await writer.close();
    }

    const [ status, stdout, stderr ] = await Promise.all([ proc.wait(), proc.stdout.text(), proc.stderr.text() ]);

    return { status, stdout, stderr };
}
