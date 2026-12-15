// Signs the update list: writes {"payload": "<manifest JSON text>", "sig": "<hex Ed25519>"}.
//   PL_UPDATE_SIGNING_KEY=<PEM> node tools/sign-manifest.js manifest.json manifest.signed.json
// (or SIGN_KEY_FILE=<path to PEM> for tests)
const crypto = require("crypto");
const fs = require("fs");
const [, , input, output] = process.argv;
const pem = process.env.SIGN_KEY_FILE ? fs.readFileSync(process.env.SIGN_KEY_FILE, "utf8")
                                      : (process.env.PL_UPDATE_SIGNING_KEY || "").replace(/\\n/g, "\n");
if (!pem.includes("PRIVATE KEY")) { console.error("no signing key"); process.exit(1); }
const payload = fs.readFileSync(input, "utf8");
const sig = crypto.sign(null, Buffer.from(payload, "utf8"), crypto.createPrivateKey(pem)).toString("hex");
fs.writeFileSync(output, JSON.stringify({ payload, sig }));
console.log("signed", input, "->", output);
