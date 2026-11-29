type FileWithPath = File & { path?: string };

export function fmtBytes(n: number, empty = "") {
  if (!n) return empty;
  if (n < 1024) return `${n} B`;
  if (n < 1024 * 1024) return `${(n / 1024).toFixed(1)} KB`;
  return `${(n / (1024 * 1024)).toFixed(1)} MB`;
}

export function fileLocalPath(file: FileWithPath) {
  const p = file.path;
  return typeof p === "string" && p ? p : "";
}

export async function ingestLocalOrUpload(
  file: File,
  addPaths: (paths: string[]) => void,
  uploadFile: (file: File) => Promise<void>,
) {
  const local = fileLocalPath(file);
  if (local) addPaths([local]);
  else await uploadFile(file);
}
