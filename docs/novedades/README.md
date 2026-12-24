# Novedades

Un archivo por versión, `X.Y.Z.md`: lo que la app enseña en **Novedades** y lo que publica GitHub. El tag lo toma de aquí: `git tag -a vX.Y.Z -F docs/novedades/X.Y.Z.md --cleanup=verbatim`. Una versión sin archivo enseña el mensaje de su tag.

## Plantilla

```markdown
**AnimeHub X.Y.Z**: qué cambia para ti, en una frase.

## Novedades
- **Dónde**: qué puedes hacer ahora.

## Mejoras
- **Dónde**: qué va mejor que antes.

## Correcciones
- Qué fallaba, como se veía.
```

- Una frase por punto, con el nombre que la app da a cada sitio (Biblioteca, Descargas, Ajustes › Red).
- Sin nada de dentro: ni bibliotecas, ni formatos, ni códigos de error, ni cómo está hecho.
- Una sección sin puntos no se pone. Una versión de parche suele ser el titular y «Correcciones».
- 25 líneas como mucho. Lo que no cambia nada para quien la usa, fuera.
