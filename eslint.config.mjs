import antfu from "@antfu/eslint-config";

export default antfu({
    stylistic: {
        indent: 4,
        quotes: "double",
        semi: true,
        braceStyle: "stroustrup",
    },
    typescript: {
        tsconfigPath: "tsconfig.json",
        overrides: {
            "ts/consistent-type-definitions": ["warn", "interface"],
            "ts/consistent-type-imports": [
                "warn",
                {
                    prefer: "type-imports",
                    fixStyle: "separate-type-imports",
                    disallowTypeAnnotations: false,
                },
            ],
            "perfectionist/sort-interfaces": "off",
            "perfectionist/sort-object-types": "off",
            "perfectionist/sort-union-types": "off",
            "perfectionist/sort-intersection-types": "off",
            "perfectionist/sort-classes": "off",
            "perfectionist/sort-objects": "off",
        },
        overridesTypeAware: {
            "ts/no-unnecessary-type-assertion": "warn",
            "ts/non-nullable-type-assertion-style": "warn",
            "ts/no-floating-promises": "warn",
            "ts/no-misused-promises": "warn",
            "ts/promise-function-async": "off",
            "ts/switch-exhaustiveness-check": "off",
            "ts/strict-boolean-expressions": "off",
            "ts/no-unsafe-assignment": "off",
            "ts/no-unsafe-member-access": "off",
            "ts/no-unsafe-call": "off",
            "ts/no-unsafe-return": "off",
            "ts/no-unsafe-argument": "off",
            "ts/unbound-method": "off",
        },
    },
    rules: {
        "no-console": "off",
        "no-empty": ["error", { allowEmptyCatch: true }],
        "antfu/if-newline": "off",
        "prefer-rest-params": "off",
    },
    ignores: [
        "native/**",
        "dist/**",
        "build/**",
        "cmake-build-verify/**",
        "js/**",
        "scripts/**",
    ],
});
