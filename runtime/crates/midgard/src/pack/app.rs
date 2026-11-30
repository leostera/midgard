//! Application resource files (`<app>.app`, and rebar3's `<app>.app.src`):
//! what an application is called, which modules it has and which
//! applications it needs. They are what `mix release` and relx build from.

use super::etf::{self, Term};

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct AppFile {
    pub name: String,
    /// The version, or the empty string when an `.app.src` computes it.
    pub vsn: String,
    pub modules: Vec<String>,
    pub applications: Vec<String>,
    pub included_applications: Vec<String>,
    pub optional_applications: Vec<String>,
}

impl AppFile {
    /// Parses `{application, Name, [{Key, Value}, ...]}.`.
    pub fn parse(text: &str) -> Result<AppFile, String> {
        let term = etf::parse_text(text).map_err(|error| error.to_string())?;
        let Term::Tuple(items) = &term else { return Err("expected {application, Name, Properties}".into()) };
        let [tag, name, properties] = items.as_slice() else {
            return Err("expected {application, Name, Properties}".into());
        };
        if tag.as_atom() != Some("application") {
            return Err("expected {application, Name, Properties}".into());
        }
        let name = name.as_atom().ok_or("the application name must be an atom")?.to_owned();
        let properties = properties.as_list().ok_or("the application properties must be a list")?;

        let mut app = AppFile {
            name,
            vsn: String::new(),
            modules: Vec::new(),
            applications: Vec::new(),
            included_applications: Vec::new(),
            optional_applications: Vec::new(),
        };
        for property in properties {
            let Term::Tuple(pair) = property else { return Err("each property must be {Key, Value}".into()) };
            let [key, value] = pair.as_slice() else { return Err("each property must be {Key, Value}".into()) };
            let key = key.as_atom().ok_or("property keys must be atoms")?;
            match key {
                "vsn" => {
                    app.vsn = match value {
                        Term::Bytes(bytes) => String::from_utf8(bytes.clone()).map_err(|_| "vsn is not UTF-8")?,
                        Term::Nil => String::new(),
                        // rebar3's `{vsn, git}` and friends, resolved at build time.
                        _ => String::new(),
                    }
                }
                "modules" => app.modules = atoms(key, value)?,
                "applications" => app.applications = atoms(key, value)?,
                "included_applications" => app.included_applications = atoms(key, value)?,
                "optional_applications" => app.optional_applications = atoms(key, value)?,
                _ => {}
            }
        }
        Ok(app)
    }

    /// Every application this one needs started or included, in file order.
    pub fn dependencies(&self) -> impl Iterator<Item = (&str, Need)> {
        let optional = |name: &String| self.optional_applications.contains(name);
        self.applications
            .iter()
            .map(move |name| (name.as_str(), if optional(name) { Need::Optional } else { Need::Required }))
            .chain(self.included_applications.iter().map(|name| (name.as_str(), Need::Required)))
    }
}

/// Whether an application must be present (`optional_applications` may not be).
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Need {
    Required,
    Optional,
}

fn atoms(key: &str, value: &Term) -> Result<Vec<String>, String> {
    let items = value.as_list().ok_or_else(|| format!("{key} must be a list of atoms"))?;
    items
        .iter()
        .map(|item| item.as_atom().map(str::to_owned).ok_or_else(|| format!("{key} must be a list of atoms")))
        .collect()
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn reads_what_mix_rebar3_and_gleam_write() {
        let mix = "{application,hello_worker,[{modules,['Elixir.HelloWorker','Elixir.HelloWorker.Greeter']},{optional_applications,[]},{applications,[kernel,stdlib,elixir,midgard,jason]},{description,\"hello_worker\"},{registered,[]},{vsn,\"0.1.0\"}]}.";
        let app = AppFile::parse(mix).unwrap();
        assert_eq!(app.name, "hello_worker");
        assert_eq!(app.vsn, "0.1.0");
        assert_eq!(app.modules, ["Elixir.HelloWorker", "Elixir.HelloWorker.Greeter"]);
        assert_eq!(app.applications, ["kernel", "stdlib", "elixir", "midgard", "jason"]);

        let gleam = "{application, gleam_worker, [\n    {vsn, \"0.1.0\"},\n    {applications, [midgard_gleam]},\n    {description, \"\"},\n    {modules, [gleam_worker]},\n    {registered, []}\n]}.\n";
        assert_eq!(AppFile::parse(gleam).unwrap().modules, ["gleam_worker"]);

        let rebar_src =
            "{application, demo, [{vsn, git}, {applications, [kernel, stdlib, jsx]}, {optional_applications, [jsx]}]}.";
        let app = AppFile::parse(rebar_src).unwrap();
        assert_eq!(app.vsn, "");
        assert_eq!(
            app.dependencies().collect::<Vec<_>>(),
            [("kernel", Need::Required), ("stdlib", Need::Required), ("jsx", Need::Optional)]
        );
    }

    #[test]
    fn rejects_other_terms() {
        assert!(AppFile::parse("{app, x, []}.").is_err());
        assert!(AppFile::parse("{application, \"x\", []}.").is_err());
        assert!(AppFile::parse("{application, x, [{modules, [\"m\"]}]}.").is_err());
    }
}
