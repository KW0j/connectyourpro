// Check the Git index, including partially staged files. Never edit user files.
const fs = require('node:fs');
const { execFileSync } = require('node:child_process');
const git = (...args) => execFileSync('git', args, { maxBuffer: 64 * 1024 * 1024 });
function reject(file, reason) {
    console.error(file + ': ' + reason);
    process.exitCode = 1;
}
function checkImage(file, data) {
    const bytes = data.toString('latin1');
    if (/Exif\x00\x00|http:\/\/ns\.adobe\.com\/|Photoshop 3\.0|(?:eXIf|iTXt|tEXt|zTXt)|EXIF|XMP /.test(bytes))
        reject(file, 'Export this image without EXIF, XMP or text metadata before staging.');
}
function checkBinary(file) {
    const data = fs.readFileSync(file);
    for (const text of [data.toString('latin1'), data.toString('utf16le'), data.subarray(1).toString('utf16le')]) {
        if (/[A-Z]:[\\/]Users[\\/]|\/home\/|\/Users\//i.test(text))
            return reject(file, 'Local user path in release binary');
    }
}
for (const file of git('ls-files', '-z').toString().split('\0')) {
    if (/\.(jpe?g|png|webp|tiff?)$/i.test(file))
        checkImage(file, git('show', ':' + file));
    if (/(^|\/)(\.env(?!\.example$)(\.|$)|id_(rsa|ed25519)$)|\.(pfx|p12|key|pem|dmp|pdb)$/i.test(file))
        reject(file, 'Check for private credentials or local debug data');
}
for (const file of process.argv.slice(2)) checkBinary(file);
