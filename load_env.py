from os.path import isfile
Import("env")

if isfile(".env"):
    with open(".env", "r") as f:
        defines = []
        for line in f:
            line = line.strip()
            if not line or line.startswith("#") or "=" not in line:
                continue
            key, value = line.split("=", 1)
            defines.append((key, env.StringifyMacro(value)))
        env.Append(CPPDEFINES=defines)
else:
    print("File .evn not accessible")